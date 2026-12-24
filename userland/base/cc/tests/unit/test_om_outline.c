/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the outlining pass: one region, nested and sibling regions,
 * the walk over the children, the renumbering, the context layout and the
 * report.
 *
 * The inputs are IR text with regions; the outlined text is compared with
 * the expected text written by hand, ir_verify accepts it, and the
 * interpreter gives the same result before outlining (team 1) and after it
 * (team 1 and the sequential team 4).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. One region: the child "<parent>.region0" with a context pointer and a
 *    thread number, the new entry block reading the context once, the
 *    parent's entry turned into the context set-up and the __zomp_fork
 *    call.
 * 2. Outer slots go by address, live-in registers by value, in the order of
 *    first use; own private slots are not in the context (report).
 * 3. The if value gives the serial flag; num_threads is passed; proc_bind
 *    flags pass unchanged.
 * 4. __zomp_thread_num calls in the region's own blocks become the thread
 *    number argument.
 * 5. calls_alloca of the child follows its alloca instructions.
 * 6. Three nested regions and three siblings: the children in order,
 *    deterministic names.
 * 7. The parent's dead blocks and moved slots are renumbered once; switch
 *    tables and parameter slots follow.
 * 8. discardable and section are inherited by the child, keep is 0.
 * 9. omp_runtime_used without a region: the ABI mark object is added.
 * 10. A module with no region and no runtime use: unchanged.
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

/* The kinds of internal error a child process is made to reach. */
enum abort_case {
	ABORT_END_OUTER_FIRST,
	ABORT_END_TWICE,
	ABORT_END_OUT_OF_RANGE,
	ABORT_BEGIN_TASK,
	ABORT_BEGIN_I64_IF,
	ABORT_BEGIN_NO_OPTIONS,
	ABORT_BEGIN_BLOCK_OPERAND,
	ABORT_BROKEN_REGION,
	ABORT_COPIES
};

/*
 * A module made from text, and the memory stream its diagnostics go to.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	char *log_text;
	size_t log_size;
	struct ir_module module;
};

/*
 * The expected exit code and output of one run.
 */
struct expected_run {
	int code;
	const char *output;
};

/*
 * The numbers one run records in its log (each a byte of the output) and
 * prints, which is also the exit code (the count).
 */
struct expected_log {
	const unsigned char *bytes;
	size_t length;
};

/*
 * The programs are lists of lines ending with NULL, joined into text.  Case
 * B: thread t writes out[t] = 10 t + 5 + 7 (a slot's value, a register's
 * value and its own private slot), and the program returns the sum of the
 * four cells.
 */

/* The module every B case starts with (before the region line). */
#define B_HEAD \
	"object $out size 16 align 4 local zero\n", \
	"declare func $__zomp_thread_num\n", \
	"func $main global () -> i32 {\n", \
	"  slot s0 size 4 align 4 local \"a\"\n", \
	"  slot s1 size 4 align 4 local \"p\"\n"

/* The blocks of every B case (after the region line). */
#define B_BODY \
	"b0:\n", \
	"  v1 = slotaddr s0\n", \
	"  store.i32 [v1+0], 5 align 4\n", \
	"  v2 = const.i32 7\n", \
	"  br b1\n", \
	"b1:\n", \
	"  v3 = slotaddr s1\n", \
	"  v4 = call.i32 $__zomp_thread_num()\n", \
	"  store.i32 [v3+0], v4 align 4\n", \
	"  br b2\n", \
	"b2:\n", \
	"  v5 = slotaddr s0\n", \
	"  v6 = load.i32 [v5+0] align 4\n", \
	"  v7 = load.i32 [v3+0] align 4\n", \
	"  v8 = mul.i32 v7, 10\n", \
	"  v9 = add.i32 v8, v6\n", \
	"  v10 = add.i32 v9, v2\n", \
	"  v11 = sext.i64.i32 v7\n", \
	"  v12 = shl.i64 v11, 2\n", \
	"  v13 = globaladdr $out\n", \
	"  v14 = add.i64 v13, v12\n", \
	"  store.i32 [v14+0], v10 align 4\n", \
	"  br b3\n", \
	"b3:\n", \
	"  v15 = load.i32 [$out+0] align 4\n", \
	"  v16 = load.i32 [$out+4] align 4\n", \
	"  v17 = load.i32 [$out+8] align 4\n", \
	"  v18 = load.i32 [$out+12] align 4\n", \
	"  v19 = add.i32 v15, v16\n", \
	"  v20 = add.i32 v19, v17\n", \
	"  v21 = add.i32 v20, v18\n", \
	"  ret v21\n", \
	"}\n"

/* The region line of a B case: the clauses are put in the middle. */
#define B_REGION(clauses) \
	"  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v3,v15) " clauses "\n"

static const char *const b_input[] = { B_HEAD, B_REGION("nthreads - if - flags 0"), B_BODY, NULL };
static const char *const d2_input[] = { B_HEAD, B_REGION("nthreads 2 if - flags 768"), B_BODY, NULL };
static const char *const d3_input[] = { B_HEAD, B_REGION("nthreads - if 0 flags 1024"), B_BODY, NULL };
static const char *const d4_input[] = { B_HEAD, B_REGION("nthreads - if 1 flags 196864"), B_BODY, NULL };

/*
 * A region whose private slot and call stand in a scope, with a call of the
 * same scope after it: outlining drops the scopes of both functions.
 */
static const char *const scoped_input[] = {
	"declare func $use\n",
	"func $main global () -> i32 {\n",
	"  scope 1 parent 0\n",
	"  slot s0 size 4 align 4 local scope 1 \"a\"\n",
	"  slot s1 size 4 align 4 local scope 1 \"p\"\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v2,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  v1 = slotaddr s0\n",
	"  store.i32 [v1+0], 5 align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v2 = slotaddr s1\n",
	"  store.i32 [v2+0], 1 align 4\n",
	"  call.void $use() scope 1\n",
	"  br b2\n",
	"b2:\n",
	"  br b3\n",
	"b3:\n",
	"  call.void $use() scope 1\n",
	"  v3 = load.i32 [v1+0] align 4\n",
	"  ret v3\n",
	"}\n",
	NULL
};

/* B with an object that already has the first child's name. */
static const char *const l1_input[] = {
	"object $main.region0 size 4 align 4 local zero\n",
	B_HEAD, B_REGION("nthreads - if - flags 0"), B_BODY, NULL
};

/* The child of B: the entry reads the two fields; the thread number call is a copy. */
static const char *const b_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"  slot s0 size 4 align 4 local \"p\"\n",
	"b0:\n",
	"  v15 = load.i64 [v1+0] align 8\n",
	"  v16 = load.i32 [v1+8] align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = slotaddr s0\n",
	"  v4 = copy.i32 v2\n",
	"  store.i32 [v3+0], v4 align 4\n",
	"  br b2\n",
	"b2:\n",
	"  v5 = copy.i64 v15\n",
	"  v6 = load.i32 [v5+0] align 4\n",
	"  v7 = load.i32 [v3+0] align 4\n",
	"  v8 = mul.i32 v7, 10\n",
	"  v9 = add.i32 v8, v6\n",
	"  v10 = add.i32 v9, v16\n",
	"  v11 = sext.i64.i32 v7\n",
	"  v12 = shl.i64 v11, 2\n",
	"  v13 = globaladdr $out\n",
	"  v14 = add.i64 v13, v12\n",
	"  store.i32 [v14+0], v10 align 4\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* The parent of B and of the D and L cases, with the dead block and the moved slot closed up (the call is put in the middle). */
#define B_PARENT_PRE \
	"func $main global () -> i32 {\n", \
	"  slot s0 size 4 align 4 taken \"a\"\n", \
	"  slot s1 size 16 align 8 taken\n", \
	"b0:\n", \
	"  v1 = slotaddr s0\n", \
	"  store.i32 [v1+0], 5 align 4\n", \
	"  v2 = const.i32 7\n", \
	"  br b1\n", \
	"b1:\n", \
	"  v22 = slotaddr s1\n", \
	"  v23 = slotaddr s0\n", \
	"  store.i64 [v22+0], v23 align 8\n", \
	"  store.i32 [v22+8], v2 align 4\n"

#define B_PARENT_POST \
	"  br b2\n", \
	"b2:\n", \
	"  v15 = load.i32 [$out+0] align 4\n", \
	"  v16 = load.i32 [$out+4] align 4\n", \
	"  v17 = load.i32 [$out+8] align 4\n", \
	"  v18 = load.i32 [$out+12] align 4\n", \
	"  v19 = add.i32 v15, v16\n", \
	"  v20 = add.i32 v19, v17\n", \
	"  v21 = add.i32 v20, v18\n", \
	"  ret v21\n", \
	"}\n"

static const char *const b_parent_lines[] = {
	B_PARENT_PRE,
	"  v24 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v24, i64 v22, i32 0, i32 0)\n",
	B_PARENT_POST, NULL
};
static const char *const d1_parent_lines[] = {
	B_PARENT_PRE,
	"  v24 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v24, i64 v22, i32 0, i32 0)\n",
	B_PARENT_POST, NULL
};
static const char *const d2_parent_lines[] = {
	B_PARENT_PRE,
	"  v24 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v24, i64 v22, i32 2, i32 768)\n",
	B_PARENT_POST, NULL
};
static const char *const d3_parent_lines[] = {
	B_PARENT_PRE,
	"  v24 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v24, i64 v22, i32 0, i32 1025)\n",
	B_PARENT_POST, NULL
};
static const char *const d4_parent_lines[] = {
	B_PARENT_PRE,
	"  v24 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v24, i64 v22, i32 0, i32 256)\n",
	B_PARENT_POST, NULL
};

/* L1: the same parent, whose child has the next name. */
static const char *const l1_parent_lines[] = {
	B_PARENT_PRE,
	"  v24 = globaladdr $main.region1\n",
	"  call.void $__zomp_fork(i64 v24, i64 v22, i32 0, i32 0)\n",
	B_PARENT_POST, NULL
};

/* C1: the order and the alignment of the fields. */
#define C1_HEAD \
	"object $out size 16 align 4 local zero\n", \
	"declare func $__zomp_thread_num\n", \
	"func $main global () -> i32 {\n", \
	"  slot s0 size 4 align 4 local \"x\"\n", \
	"  slot s1 size 4 align 4 local \"priv\"\n"

#define C1_BLOCKS \
	"b0:\n", \
	"  v1 = const.i8 3\n", \
	"  v2 = const.i64 40\n", \
	"  v3 = const.i32 500\n", \
	"  v4 = const.f64 0x3ff8000000000000\n", \
	"  v5 = slotaddr s0\n", \
	"  store.i32 [v5+0], 9 align 4\n", \
	"  br b1\n"

#define C1_EXIT \
	"b4:\n", \
	"  v23 = load.i32 [$out+0] align 4\n", \
	"  v24 = load.i32 [$out+4] align 4\n", \
	"  v25 = load.i32 [$out+8] align 4\n", \
	"  v26 = load.i32 [$out+12] align 4\n", \
	"  v27 = add.i32 v23, v24\n", \
	"  v28 = add.i32 v27, v25\n", \
	"  v29 = add.i32 v28, v26\n", \
	"  ret v29\n", \
	"}\n"

static const char *const c1_input[] = {
	C1_HEAD,
	"  omp parallel r0 parent - blocks [b1,b4) slots [s1,s2) vregs [v6,v23) nthreads - if - flags 0\n",
	C1_BLOCKS,
	"b1:\n",
	"  v6 = slotaddr s1\n",
	"  v7 = sext.i32.i8 v1\n",
	"  store.i32 [v6+0], v7 align 4\n",
	"  v8 = slotaddr s0\n",
	"  br b2\n",
	"b2:\n",
	"  v9 = load.i32 [v8+0] align 4\n",
	"  v10 = load.i32 [v6+0] align 4\n",
	"  v11 = add.i32 v10, v9\n",
	"  v12 = add.i32 v11, v3\n",
	"  v13 = trunc.i32.i64 v2\n",
	"  v14 = trunc.i32.i64 v2\n",
	"  v15 = add.i32 v12, v13\n",
	"  br b3\n",
	"b3:\n",
	"  v16 = fptosi.i32.f64 v4\n",
	"  v17 = add.i32 v15, v16\n",
	"  v18 = call.i32 $__zomp_thread_num()\n",
	"  v19 = sext.i64.i32 v18\n",
	"  v20 = shl.i64 v19, 2\n",
	"  v21 = globaladdr $out\n",
	"  v22 = add.i64 v21, v20\n",
	"  store.i32 [v22+0], v17 align 4\n",
	"  br b4\n",
	C1_EXIT, NULL
};

static const char *const c1_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 taken \"x\"\n",
	"  slot s1 size 40 align 8 taken\n",
	C1_BLOCKS,
	"b1:\n",
	"  v30 = slotaddr s1\n",
	"  store.i8 [v30+0], v1 align 1\n",
	"  v31 = slotaddr s0\n",
	"  store.i64 [v30+8], v31 align 8\n",
	"  store.i32 [v30+16], v3 align 4\n",
	"  store.i64 [v30+24], v2 align 8\n",
	"  store.f64 [v30+32], v4 align 8\n",
	"  v32 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v32, i64 v30, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v23 = load.i32 [$out+0] align 4\n",
	"  v24 = load.i32 [$out+4] align 4\n",
	"  v25 = load.i32 [$out+8] align 4\n",
	"  v26 = load.i32 [$out+12] align 4\n",
	"  v27 = add.i32 v23, v24\n",
	"  v28 = add.i32 v27, v25\n",
	"  v29 = add.i32 v28, v26\n",
	"  ret v29\n",
	"}\n",
	NULL
};

static const char *const c1_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"  slot s0 size 4 align 4 local \"priv\"\n",
	"b0:\n",
	"  v20 = load.i8 [v1+0] align 1\n",
	"  v21 = load.i64 [v1+8] align 8\n",
	"  v22 = load.i32 [v1+16] align 4\n",
	"  v23 = load.i64 [v1+24] align 8\n",
	"  v24 = load.f64 [v1+32] align 8\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = slotaddr s0\n",
	"  v4 = sext.i32.i8 v20\n",
	"  store.i32 [v3+0], v4 align 4\n",
	"  v5 = copy.i64 v21\n",
	"  br b2\n",
	"b2:\n",
	"  v6 = load.i32 [v5+0] align 4\n",
	"  v7 = load.i32 [v3+0] align 4\n",
	"  v8 = add.i32 v7, v6\n",
	"  v9 = add.i32 v8, v22\n",
	"  v10 = trunc.i32.i64 v23\n",
	"  v11 = trunc.i32.i64 v23\n",
	"  v12 = add.i32 v9, v10\n",
	"  br b3\n",
	"b3:\n",
	"  v13 = fptosi.i32.f64 v24\n",
	"  v14 = add.i32 v12, v13\n",
	"  v15 = copy.i32 v2\n",
	"  v16 = sext.i64.i32 v15\n",
	"  v17 = shl.i64 v16, 2\n",
	"  v18 = globaladdr $out\n",
	"  v19 = add.i64 v18, v17\n",
	"  store.i32 [v19+0], v14 align 4\n",
	"  br b4\n",
	"b4:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* M1: the same shape on a target with 4-byte pointers (no thread number, one cell). */
#define M1_BLOCKS \
	"b0:\n", \
	"  v1 = const.i8 3\n", \
	"  v2 = const.i64 40\n", \
	"  v3 = const.i32 500\n", \
	"  v4 = const.f64 0x3ff8000000000000\n", \
	"  v5 = slotaddr s0\n", \
	"  store.i32 [v5+0], 9 align 4\n", \
	"  br b1\n"

#define M1_TAIL \
	"b3:\n", \
	"  v14 = load.i32 [$out+0] align 4\n", \
	"  ret v14\n", \
	"}\n"

static const char *const m1_input[] = {
	"object $out size 4 align 4 local zero\n",
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 local \"x\"\n",
	"  slot s1 size 4 align 4 local \"priv\"\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v6,v14) nthreads - if - flags 0\n",
	M1_BLOCKS,
	"b1:\n",
	"  v6 = slotaddr s1\n",
	"  v7 = sext.i32.i8 v1\n",
	"  store.i32 [v6+0], v7 align 4\n",
	"  v8 = slotaddr s0\n",
	"  v9 = load.i32 [v8+0] align 4\n",
	"  v10 = add.i32 v9, v3\n",
	"  br b2\n",
	"b2:\n",
	"  v11 = trunc.i32.i64 v2\n",
	"  v12 = fptosi.i32.f64 v4\n",
	"  v13 = add.i32 v11, v12\n",
	"  store.i32 [$out+0], v13 align 4\n",
	"  br b3\n",
	M1_TAIL, NULL
};

static const char *const m1_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 taken \"x\"\n",
	"  slot s1 size 32 align 8 taken\n",
	M1_BLOCKS,
	"b1:\n",
	"  v15 = slotaddr s1\n",
	"  store.i8 [v15+0], v1 align 1\n",
	"  v16 = slotaddr s0\n",
	"  store.i32 [v15+4], v16 align 4\n",
	"  store.i32 [v15+8], v3 align 4\n",
	"  store.i64 [v15+16], v2 align 8\n",
	"  store.f64 [v15+24], v4 align 8\n",
	"  v17 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i32 v17, i32 v15, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v14 = load.i32 [$out+0] align 4\n",
	"  ret v14\n",
	"}\n",
	NULL
};

/* The entry of the child of M1 reads each field with its own offset. */
static const char *const m1_loads[] = {
	"  v11 = load.i8 [v1+0] align 1\n",
	"  v12 = load.i32 [v1+4] align 4\n",
	"  v13 = load.i32 [v1+8] align 4\n",
	"  v14 = load.i64 [v1+16] align 8\n",
	"  v15 = load.f64 [v1+24] align 8\n",
	NULL
};

/* C2: a region that uses nothing from outside has no context. */
static const char *const c2_input[] = {
	"object $out size 16 align 4 local zero\n",
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v1,v2) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v1 = globaladdr $out\n",
	"  store.i32 [v1+0], 77 align 4\n",
	"  br b2\n",
	"b2:\n",
	"  v2 = load.i32 [$out+0] align 4\n",
	"  ret v2\n",
	"}\n",
	NULL
};

static const char *const c2_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v3, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v2 = load.i32 [$out+0] align 4\n",
	"  ret v2\n",
	"}\n",
	NULL
};

static const char *const c2_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = globaladdr $out\n",
	"  store.i32 [v3+0], 77 align 4\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* D5: the clause registers, with the if value 0 and 1. */
#define D5_HEAD \
	"object $out size 16 align 4 local zero\n", \
	"declare func $__zomp_thread_num\n", \
	"func $main global () -> i32 {\n", \
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v3,v8) nthreads v1 if v2 flags 768\n", \
	"b0:\n", \
	"  v1 = const.i32 3\n"

#define D5_BODY \
	"  br b1\n", \
	"b1:\n", \
	"  v3 = call.i32 $__zomp_thread_num()\n", \
	"  v4 = sext.i64.i32 v3\n", \
	"  v5 = shl.i64 v4, 2\n", \
	"  v6 = globaladdr $out\n", \
	"  v7 = add.i64 v6, v5\n", \
	"  store.i32 [v7+0], v1 align 4\n", \
	"  br b2\n"

#define D5_TAIL \
	"b2:\n", \
	"  v8 = load.i32 [$out+0] align 4\n", \
	"  v9 = load.i32 [$out+4] align 4\n", \
	"  v10 = load.i32 [$out+8] align 4\n", \
	"  v11 = load.i32 [$out+12] align 4\n", \
	"  v12 = add.i32 v8, v9\n", \
	"  v13 = add.i32 v12, v10\n", \
	"  v14 = add.i32 v13, v11\n", \
	"  ret v14\n", \
	"}\n"

static const char *const d5_input_0[] = { D5_HEAD, "  v2 = const.i32 0\n", D5_BODY, D5_TAIL, NULL };
static const char *const d5_input_1[] = { D5_HEAD, "  v2 = const.i32 1\n", D5_BODY, D5_TAIL, NULL };

#define D5_PARENT_PRE \
	"func $main global () -> i32 {\n", \
	"  slot s0 size 4 align 4 taken\n", \
	"b0:\n", \
	"  v1 = const.i32 3\n"

#define D5_PARENT_POST \
	"  br b1\n", \
	"b1:\n", \
	"  v15 = slotaddr s0\n", \
	"  store.i32 [v15+0], v1 align 4\n", \
	"  v16 = icmp.eq.i32 v2, 0\n", \
	"  v17 = or.i32 v16, 768\n", \
	"  v18 = globaladdr $main.region0\n", \
	"  call.void $__zomp_fork(i64 v18, i64 v15, i32 v1, i32 v17)\n", \
	"  br b2\n", \
	D5_TAIL

static const char *const d5_parent_0[] = { D5_PARENT_PRE, "  v2 = const.i32 0\n", D5_PARENT_POST, NULL };
static const char *const d5_parent_1[] = { D5_PARENT_PRE, "  v2 = const.i32 1\n", D5_PARENT_POST, NULL };

/* E1: the thread number inside the region and inside a function it calls. */
static const char *const e1_input[] = {
	"declare func $__zomp_thread_num\n",
	"declare func $putchar\n",
	"func $h local () -> i32 {\n",
	"b0:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  ret v1\n",
	"}\n",
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v10) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  v2 = add.i32 v1, 48\n",
	"  v3 = call.i32 $putchar(i32 v2)\n",
	"  v4 = call.i32 $h()\n",
	"  v5 = add.i32 v4, 97\n",
	"  v6 = call.i32 $putchar(i32 v5)\n",
	"  br b2\n",
	"b2:\n",
	"  v7 = call.i32 $__zomp_thread_num()\n",
	"  v8 = add.i32 v7, 48\n",
	"  v9 = call.i32 $putchar(i32 v8)\n",
	"  br b3\n",
	"b3:\n",
	"  ret 0\n",
	"}\n",
	NULL
};

static const char *const e1_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v10 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v10, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  ret 0\n",
	"}\n",
	NULL
};

static const char *const e1_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = copy.i32 v2\n",
	"  v4 = add.i32 v3, 48\n",
	"  v5 = call.i32 $putchar(i32 v4)\n",
	"  v6 = call.i32 $h()\n",
	"  v7 = add.i32 v6, 97\n",
	"  v8 = call.i32 $putchar(i32 v7)\n",
	"  br b2\n",
	"b2:\n",
	"  v9 = copy.i32 v2\n",
	"  v10 = add.i32 v9, 48\n",
	"  v11 = call.i32 $putchar(i32 v10)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

static const char *const e1_h_lines[] = {
	"func $h local () -> i32 {\n",
	"b0:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  ret v1\n",
	"}\n",
	NULL
};

/* E2: no __zomp_thread_num in the module. */
static const char *const e2_input[] = {
	"declare func $putchar\n",
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v1,v2) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v1 = call.i32 $putchar(i32 65)\n",
	"  br b2\n",
	"b2:\n",
	"  ret 0\n",
	"}\n",
	NULL
};

static const char *const e2_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = call.i32 $putchar(i32 65)\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* F1: three functions; alloca in and out of the region, only out of it, and stack save and restore in it. */
static const char *const f1_input[] = {
	"declare func $putchar\n",
	"func $fa local () -> void {\n",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v2,v5) nthreads - if - flags 0\n",
	"b0:\n",
	"  v1 = alloca 16 align 8\n",
	"  br b1\n",
	"b1:\n",
	"  v2 = alloca 16 align 8\n",
	"  store.i32 [v2+0], 65 align 4\n",
	"  v3 = load.i32 [v2+0] align 4\n",
	"  v4 = call.i32 $putchar(i32 v3)\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	"func $fb local () -> void {\n",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v2,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  v1 = alloca 16 align 8\n",
	"  br b1\n",
	"b1:\n",
	"  v2 = call.i32 $putchar(i32 66)\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	"func $fc local () -> void {\n",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s0) vregs [v1,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v1 = stacksave\n",
	"  v2 = call.i32 $putchar(i32 67)\n",
	"  stackrestore v1\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	"func $main global () -> i32 {\n",
	"b0:\n",
	"  call.void $fa()\n",
	"  call.void $fb()\n",
	"  call.void $fc()\n",
	"  ret 0\n",
	"}\n",
	NULL
};

static const char *const f1_fa_lines[] = {
	"func $fa local () -> void {\n",
	"b0:\n",
	"  v1 = alloca 16 align 8\n",
	"  br b1\n",
	"b1:\n",
	"  v5 = globaladdr $fa.region0\n",
	"  call.void $__zomp_fork(i64 v5, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	NULL
};
static const char *const f1_fb_lines[] = {
	"func $fb local () -> void {\n",
	"b0:\n",
	"  v1 = alloca 16 align 8\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = globaladdr $fb.region1\n",
	"  call.void $__zomp_fork(i64 v3, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	NULL
};
static const char *const f1_fc_lines[] = {
	"func $fc local () -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = globaladdr $fc.region2\n",
	"  call.void $__zomp_fork(i64 v3, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* G1: two sibling regions described in the reverse of their order in the function. */
static const char *const g1_input[] = {
	"declare func $putchar\n",
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b4,b6) slots [s0,s0) vregs [v3,v4) nthreads - if - flags 0\n",
	"  omp parallel r1 parent - blocks [b1,b3) slots [s0,s0) vregs [v2,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  v1 = const.i32 66\n",
	"  br b1\n",
	"b1:\n",
	"  v2 = call.i32 $putchar(i32 65)\n",
	"  br b2\n",
	"b2:\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  v3 = call.i32 $putchar(i32 v1)\n",
	"  br b5\n",
	"b5:\n",
	"  br b6\n",
	"b6:\n",
	"  ret 0\n",
	"}\n",
	NULL
};

static const char *const g1_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 taken\n",
	"b0:\n",
	"  v1 = const.i32 66\n",
	"  br b1\n",
	"b1:\n",
	"  v4 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v4, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  br b3\n",
	"b3:\n",
	"  v5 = slotaddr s0\n",
	"  store.i32 [v5+0], v1 align 4\n",
	"  v6 = globaladdr $main.region1\n",
	"  call.void $__zomp_fork(i64 v6, i64 v5, i32 0, i32 0)\n",
	"  br b4\n",
	"b4:\n",
	"  ret 0\n",
	"}\n",
	NULL
};

/* C3: an outer slot and outer registers used again and again, and an own slot whose address escapes. */
static const char *const c3_input[] = {
	"object $out size 16 align 4 local zero\n",
	"object $cell size 8 align 8 local zero\n",
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 local \"x\"\n",
	"  slot s1 size 8 align 8 taken \"t\"\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s1,s2) vregs [v4,v11) nthreads - if - flags 0\n",
	"b0:\n",
	"  v1 = const.i32 3\n",
	"  v2 = const.i32 4\n",
	"  v3 = slotaddr s0\n",
	"  store.i32 [v3+0], 0 align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v4 = slotaddr s0\n",
	"  v5 = add.i32 v1, v2\n",
	"  store.i32 [v4+0], v5 align 4\n",
	"  v6 = slotaddr s1\n",
	"  store.i64 [$cell+0], v6 align 8\n",
	"  br b2\n",
	"b2:\n",
	"  v7 = slotaddr s0\n",
	"  v8 = load.i32 [v7+0] align 4\n",
	"  v9 = add.i32 v8, v1\n",
	"  v10 = globaladdr $out\n",
	"  store.i32 [v10+0], v9 align 4\n",
	"  br b3\n",
	"b3:\n",
	"  v11 = load.i32 [$out+0] align 4\n",
	"  ret v11\n",
	"}\n",
	NULL
};

static const char *const c3_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"  slot s0 size 8 align 8 taken \"t\"\n",
	"b0:\n",
	"  v10 = load.i64 [v1+0] align 8\n",
	"  v11 = load.i32 [v1+8] align 4\n",
	"  v12 = load.i32 [v1+12] align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = copy.i64 v10\n",
	"  v4 = add.i32 v11, v12\n",
	"  store.i32 [v3+0], v4 align 4\n",
	"  v5 = slotaddr s0\n",
	"  store.i64 [$cell+0], v5 align 8\n",
	"  br b2\n",
	"b2:\n",
	"  v6 = copy.i64 v10\n",
	"  v7 = load.i32 [v6+0] align 4\n",
	"  v8 = add.i32 v7, v11\n",
	"  v9 = globaladdr $out\n",
	"  store.i32 [v9+0], v8 align 4\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* S1: a switch in the region, whose blocks move by one. */
static const char *const s1_input[] = {
	"object $out size 16 align 4 local zero\n",
	"declare func $__zomp_thread_num\n",
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b2,b6) slots [s0,s0) vregs [v1,v7) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  v2 = and.i32 v1, 1\n",
	"  v3 = sext.i64.i32 v1\n",
	"  v4 = shl.i64 v3, 2\n",
	"  v5 = globaladdr $out\n",
	"  v6 = add.i64 v5, v4\n",
	"  switch.i32 v2 [0: b3, 1: b4] default b5\n",
	"b3:\n",
	"  store.i32 [v6+0], 10 align 4\n",
	"  br b5\n",
	"b4:\n",
	"  store.i32 [v6+0], 20 align 4\n",
	"  br b5\n",
	"b5:\n",
	"  br b6\n",
	"b6:\n",
	"  v7 = load.i32 [$out+0] align 4\n",
	"  v8 = load.i32 [$out+4] align 4\n",
	"  v9 = load.i32 [$out+8] align 4\n",
	"  v10 = load.i32 [$out+12] align 4\n",
	"  v11 = add.i32 v7, v8\n",
	"  v12 = add.i32 v11, v9\n",
	"  v13 = add.i32 v12, v10\n",
	"  ret v13\n",
	"}\n",
	NULL
};

static const char *const s1_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v14 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v14, i64 0, i32 0, i32 0)\n",
	"  br b3\n",
	"b3:\n",
	"  v7 = load.i32 [$out+0] align 4\n",
	"  v8 = load.i32 [$out+4] align 4\n",
	"  v9 = load.i32 [$out+8] align 4\n",
	"  v10 = load.i32 [$out+12] align 4\n",
	"  v11 = add.i32 v7, v8\n",
	"  v12 = add.i32 v11, v9\n",
	"  v13 = add.i32 v12, v10\n",
	"  ret v13\n",
	"}\n",
	NULL
};

static const char *const s1_child_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = copy.i32 v2\n",
	"  v4 = and.i32 v3, 1\n",
	"  v5 = sext.i64.i32 v3\n",
	"  v6 = shl.i64 v5, 2\n",
	"  v7 = globaladdr $out\n",
	"  v8 = add.i64 v7, v6\n",
	"  switch.i32 v4 [0: b2, 1: b3] default b4\n",
	"b2:\n",
	"  store.i32 [v8+0], 10 align 4\n",
	"  br b4\n",
	"b3:\n",
	"  store.i32 [v8+0], 20 align 4\n",
	"  br b4\n",
	"b4:\n",
	"  br b5\n",
	"b5:\n",
	"  ret\n",
	"}\n",
	NULL
};

/*
 * The N cases: the module head every one starts with (declarations, the log
 * of 32 numbers and its count k), $rec(v), which appends a number to the log,
 * and $dump(), which prints the log one byte per number and returns the count.
 */
#define N_DECLS \
	"declare func $__zomp_thread_num\n", \
	"declare func $__zomp_team_size\n", \
	"declare func $putchar\n", \
	"object $log size 128 align 4 local zero\n", \
	"object $k size 4 align 4 local zero\n"

#define N_REC \
	"func $rec local (i32 v1) -> void {\n", \
	"b0:\n", \
	"  v2 = load.i32 [$k+0] align 4\n", \
	"  v3 = zext.i64.i32 v2\n", \
	"  v4 = shl.i64 v3, 2\n", \
	"  v5 = globaladdr $log\n", \
	"  v6 = add.i64 v5, v4\n", \
	"  store.i32 [v6+0], v1 align 4\n", \
	"  v7 = add.i32 v2, 1\n", \
	"  store.i32 [$k+0], v7 align 4\n", \
	"  ret\n", \
	"}\n"

#define N_DUMP \
	"func $dump local () -> i32 {\n", \
	"b0:\n", \
	"  v1 = load.i32 [$k+0] align 4\n", \
	"  v2 = const.i32 0\n", \
	"  br b1\n", \
	"b1:\n", \
	"  v3 = icmp.slt.i32 v2, v1\n", \
	"  cbr v3, b2, b3\n", \
	"b2:\n", \
	"  v4 = zext.i64.i32 v2\n", \
	"  v5 = shl.i64 v4, 2\n", \
	"  v6 = globaladdr $log\n", \
	"  v7 = add.i64 v6, v5\n", \
	"  v8 = load.i32 [v7+0] align 4\n", \
	"  v9 = call.i32 $putchar(i32 v8)\n", \
	"  v2 = add.i32 v2, 1\n", \
	"  br b1\n", \
	"b3:\n", \
	"  ret v1\n", \
	"}\n"

#define N_HEAD N_DECLS, N_REC, N_DUMP

/* N1: three regions, one inside the other.  The slot "a" holds 5; vm is 30. */
static const char *const n1_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 local \"a\"\n",
	"  omp parallel r0 parent - blocks [b1,b8) slots [s1,s1) vregs [v2,v14) nthreads - if - flags 0\n",
	"  omp parallel r1 parent r0 blocks [b2,b7) slots [s1,s1) vregs [v8,v14) nthreads - if - flags 0\n",
	"  omp parallel r2 parent r1 blocks [b4,b6) slots [s1,s1) vregs [v10,v14) nthreads - if - flags 0\n",
	"b0:\n",
	"  v1 = slotaddr s0\n",
	"  store.i32 [v1+0], 5 align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v2 = slotaddr s0\n",
	"  v3 = call.i32 $__zomp_thread_num()\n",
	"  v4 = mul.i32 v3, 16\n",
	"  v5 = call.i32 $__zomp_team_size()\n",
	"  v6 = add.i32 v4, v5\n",
	"  call.void $rec(i32 v6)\n",
	"  v7 = const.i32 30\n",
	"  br b2\n",
	"b2:\n",
	"  br b3\n",
	"b3:\n",
	"  v8 = call.i32 $__zomp_thread_num()\n",
	"  v9 = add.i32 v8, 100\n",
	"  call.void $rec(i32 v9)\n",
	"  br b4\n",
	"b4:\n",
	"  br b5\n",
	"b5:\n",
	"  v10 = load.i32 [v2+0] align 4\n",
	"  v11 = call.i32 $__zomp_thread_num()\n",
	"  v12 = add.i32 v10, v11\n",
	"  v13 = add.i32 v12, 200\n",
	"  call.void $rec(i32 v13)\n",
	"  call.void $rec(i32 v7)\n",
	"  br b6\n",
	"b6:\n",
	"  br b7\n",
	"b7:\n",
	"  br b8\n",
	"b8:\n",
	"  v14 = call.i32 $dump()\n",
	"  ret v14\n",
	"}\n",
	NULL
};

/* The parent of N1: the outermost region is gone, its blocks 2 to 7 closed up. */
static const char *const n1_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 taken \"a\"\n",
	"  slot s1 size 8 align 8 taken\n",
	"b0:\n",
	"  v1 = slotaddr s0\n",
	"  store.i32 [v1+0], 5 align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v15 = slotaddr s1\n",
	"  v16 = slotaddr s0\n",
	"  store.i64 [v15+0], v16 align 8\n",
	"  v17 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v17, i64 v15, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v14 = call.i32 $dump()\n",
	"  ret v14\n",
	"}\n",
	NULL
};

/* The child of the outermost region: the middle region is gone from it too; the thread number call of the middle region's own code is still there. */
static const char *const n1_region0_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"  slot s0 size 16 align 8 taken\n",
	"b0:\n",
	"  v15 = load.i64 [v1+0] align 8\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = copy.i64 v15\n",
	"  v4 = copy.i32 v2\n",
	"  v5 = mul.i32 v4, 16\n",
	"  v6 = call.i32 $__zomp_team_size()\n",
	"  v7 = add.i32 v5, v6\n",
	"  call.void $rec(i32 v7)\n",
	"  v8 = const.i32 30\n",
	"  br b2\n",
	"b2:\n",
	"  v16 = slotaddr s0\n",
	"  store.i64 [v16+0], v3 align 8\n",
	"  store.i32 [v16+8], v8 align 4\n",
	"  v17 = globaladdr $main.region0.region1\n",
	"  call.void $__zomp_fork(i64 v17, i64 v16, i32 0, i32 0)\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  ret\n",
	"}\n",
	NULL
};

static const char *const n1_region1_lines[] = {
	"func $main.region0.region1 local (i64 v1, i32 v2) -> void {\n",
	"  slot s0 size 16 align 8 taken\n",
	"b0:\n",
	"  v9 = load.i64 [v1+0] align 8\n",
	"  v10 = load.i32 [v1+8] align 4\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = copy.i32 v2\n",
	"  v4 = add.i32 v3, 100\n",
	"  call.void $rec(i32 v4)\n",
	"  br b3\n",
	"b3:\n",
	"  v11 = slotaddr s0\n",
	"  store.i64 [v11+0], v9 align 8\n",
	"  store.i32 [v11+8], v10 align 4\n",
	"  v12 = globaladdr $main.region0.region1.region2\n",
	"  call.void $__zomp_fork(i64 v12, i64 v11, i32 0, i32 0)\n",
	"  br b4\n",
	"b4:\n",
	"  br b5\n",
	"b5:\n",
	"  ret\n",
	"}\n",
	NULL
};

static const char *const n1_region2_lines[] = {
	"func $main.region0.region1.region2 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  v7 = load.i64 [v1+0] align 8\n",
	"  v8 = load.i32 [v1+8] align 4\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = load.i32 [v7+0] align 4\n",
	"  v4 = copy.i32 v2\n",
	"  v5 = add.i32 v3, v4\n",
	"  v6 = add.i32 v5, 200\n",
	"  call.void $rec(i32 v6)\n",
	"  call.void $rec(i32 v8)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* N2: three sibling regions; the thread t of region k records 10 + k + 16 t. */
static const char *const n2_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v4) nthreads - if - flags 0\n",
	"  omp parallel r1 parent - blocks [b4,b6) slots [s0,s0) vregs [v4,v7) nthreads - if - flags 0\n",
	"  omp parallel r2 parent - blocks [b7,b9) slots [s0,s0) vregs [v7,v10) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  v2 = mul.i32 v1, 16\n",
	"  v3 = add.i32 v2, 10\n",
	"  call.void $rec(i32 v3)\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  br b5\n",
	"b5:\n",
	"  v4 = call.i32 $__zomp_thread_num()\n",
	"  v5 = mul.i32 v4, 16\n",
	"  v6 = add.i32 v5, 11\n",
	"  call.void $rec(i32 v6)\n",
	"  br b6\n",
	"b6:\n",
	"  br b7\n",
	"b7:\n",
	"  br b8\n",
	"b8:\n",
	"  v7 = call.i32 $__zomp_thread_num()\n",
	"  v8 = mul.i32 v7, 16\n",
	"  v9 = add.i32 v8, 12\n",
	"  call.void $rec(i32 v9)\n",
	"  br b9\n",
	"b9:\n",
	"  v10 = call.i32 $dump()\n",
	"  ret v10\n",
	"}\n",
	NULL
};

/* N3: a region with a region inside it, then a sibling region. */
static const char *const n3_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b6) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0\n",
	"  omp parallel r1 parent r0 blocks [b3,b5) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0\n",
	"  omp parallel r2 parent - blocks [b7,b9) slots [s0,s0) vregs [v1,v1) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  call.void $rec(i32 1)\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  call.void $rec(i32 2)\n",
	"  br b5\n",
	"b5:\n",
	"  br b6\n",
	"b6:\n",
	"  br b7\n",
	"b7:\n",
	"  br b8\n",
	"b8:\n",
	"  call.void $rec(i32 3)\n",
	"  br b9\n",
	"b9:\n",
	"  v1 = call.i32 $dump()\n",
	"  ret v1\n",
	"}\n",
	NULL
};

/* N5: the slot s0 is outside the region, s1 and s2 are its own, s3 is made after it; the exit block holds a switch. */
#define N5_TEXT(value) \
	N_HEAD, \
	"func $main global () -> i32 {\n", \
	"  slot s0 size 4 align 4 local \"x\"\n", \
	"  slot s1 size 4 align 4 local \"p\"\n", \
	"  slot s2 size 4 align 4 local \"q\"\n", \
	"  slot s3 size 4 align 4 local \"y\"\n", \
	"  omp parallel r0 parent - blocks [b1,b4) slots [s1,s3) vregs [v3,v12) nthreads - if - flags 0\n", \
	"b0:\n", \
	"  v1 = const.i32 " value "\n", \
	"  v2 = slotaddr s0\n", \
	"  store.i32 [v2+0], 7 align 4\n", \
	"  br b1\n", \
	"b1:\n", \
	"  br b2\n", \
	"b2:\n", \
	"  v3 = slotaddr s1\n", \
	"  v4 = call.i32 $__zomp_thread_num()\n", \
	"  store.i32 [v3+0], v4 align 4\n", \
	"  v5 = slotaddr s2\n", \
	"  store.i32 [v5+0], 3 align 4\n", \
	"  br b3\n", \
	"b3:\n", \
	"  v6 = slotaddr s0\n", \
	"  v7 = load.i32 [v6+0] align 4\n", \
	"  v8 = load.i32 [v3+0] align 4\n", \
	"  v9 = load.i32 [v5+0] align 4\n", \
	"  v10 = add.i32 v7, v8\n", \
	"  v11 = add.i32 v10, v9\n", \
	"  call.void $rec(i32 v11)\n", \
	"  br b4\n", \
	"b4:\n", \
	"  switch.i32 v1 [0: b5, 1: b6] default b7\n", \
	"b5:\n", \
	"  v12 = slotaddr s3\n", \
	"  store.i32 [v12+0], 20 align 4\n", \
	"  br b8\n", \
	"b6:\n", \
	"  v13 = slotaddr s3\n", \
	"  store.i32 [v13+0], 30 align 4\n", \
	"  br b8\n", \
	"b7:\n", \
	"  v14 = slotaddr s3\n", \
	"  store.i32 [v14+0], 40 align 4\n", \
	"  br b8\n", \
	"b8:\n", \
	"  v15 = slotaddr s3\n", \
	"  v16 = load.i32 [v15+0] align 4\n", \
	"  call.void $rec(i32 v16)\n", \
	"  v17 = call.i32 $dump()\n", \
	"  ret v17\n", \
	"}\n"

static const char *const n5_input_0[] = { N5_TEXT("0"), NULL };
static const char *const n5_input_1[] = { N5_TEXT("1"), NULL };
static const char *const n5_input_2[] = { N5_TEXT("2"), NULL };

/* The parent of N5 (value 0): blocks 2 and 3, slots s1 and s2 are gone, the context is the last slot. */
static const char *const n5_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 taken \"x\"\n",
	"  slot s1 size 4 align 4 local \"y\"\n",
	"  slot s2 size 8 align 8 taken\n",
	"b0:\n",
	"  v1 = const.i32 0\n",
	"  v2 = slotaddr s0\n",
	"  store.i32 [v2+0], 7 align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v18 = slotaddr s2\n",
	"  v19 = slotaddr s0\n",
	"  store.i64 [v18+0], v19 align 8\n",
	"  v20 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v20, i64 v18, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  switch.i32 v1 [0: b3, 1: b4] default b5\n",
	"b3:\n",
	"  v12 = slotaddr s1\n",
	"  store.i32 [v12+0], 20 align 4\n",
	"  br b6\n",
	"b4:\n",
	"  v13 = slotaddr s1\n",
	"  store.i32 [v13+0], 30 align 4\n",
	"  br b6\n",
	"b5:\n",
	"  v14 = slotaddr s1\n",
	"  store.i32 [v14+0], 40 align 4\n",
	"  br b6\n",
	"b6:\n",
	"  v15 = slotaddr s1\n",
	"  v16 = load.i32 [v15+0] align 4\n",
	"  call.void $rec(i32 v16)\n",
	"  v17 = call.i32 $dump()\n",
	"  ret v17\n",
	"}\n",
	NULL
};

/* N6: a function that is discardable and in a section, and one that is kept; each has a region. */
static const char *const n6_input[] = {
	N_HEAD,
	"func $g local discardable section \".text.omp\" () -> void {\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  v2 = add.i32 v1, 1\n",
	"  call.void $rec(i32 v2)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	"func $kept local keep () -> void {\n",
	"  omp parallel r0 parent - blocks [b1,b3) slots [s0,s0) vregs [v1,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  v2 = add.i32 v1, 100\n",
	"  call.void $rec(i32 v2)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	"func $main global () -> i32 {\n",
	"b0:\n",
	"  call.void $g()\n",
	"  call.void $kept()\n",
	"  v1 = call.i32 $dump()\n",
	"  ret v1\n",
	"}\n",
	NULL
};

/* N7: the number of threads of the region inside is made outside the outer region. */
static const char *const n7_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b5) slots [s0,s0) vregs [v2,v3) nthreads - if - flags 0\n",
	"  omp parallel r1 parent r0 blocks [b2,b4) slots [s0,s0) vregs [v2,v3) nthreads v1 if - flags 0\n",
	"b0:\n",
	"  v1 = const.i32 2\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  br b3\n",
	"b3:\n",
	"  v2 = call.i32 $__zomp_team_size()\n",
	"  call.void $rec(i32 v2)\n",
	"  br b4\n",
	"b4:\n",
	"  br b5\n",
	"b5:\n",
	"  v3 = call.i32 $dump()\n",
	"  ret v3\n",
	"}\n",
	NULL
};

static const char *const n7_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 taken\n",
	"b0:\n",
	"  v1 = const.i32 2\n",
	"  br b1\n",
	"b1:\n",
	"  v4 = slotaddr s0\n",
	"  store.i32 [v4+0], v1 align 4\n",
	"  v5 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v5, i64 v4, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = call.i32 $dump()\n",
	"  ret v3\n",
	"}\n",
	NULL
};

static const char *const n7_region0_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  v4 = load.i32 [v1+0] align 4\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v5 = globaladdr $main.region0.region1\n",
	"  call.void $__zomp_fork(i64 v5, i64 0, i32 v4, i32 0)\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  ret\n",
	"}\n",
	NULL
};

static const char *const n7_region1_lines[] = {
	"func $main.region0.region1 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = call.i32 $__zomp_team_size()\n",
	"  call.void $rec(i32 v3)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* N8: the thread number is asked in the code of the outer region, in the region inside, and in the block that follows the region inside. */
static const char *const n8_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b6) slots [s0,s0) vregs [v1,v6) nthreads - if - flags 0\n",
	"  omp parallel r1 parent r0 blocks [b3,b5) slots [s0,s0) vregs [v2,v4) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v1 = call.i32 $__zomp_thread_num()\n",
	"  call.void $rec(i32 v1)\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  v2 = call.i32 $__zomp_thread_num()\n",
	"  v3 = add.i32 v2, 100\n",
	"  call.void $rec(i32 v3)\n",
	"  br b5\n",
	"b5:\n",
	"  v4 = call.i32 $__zomp_thread_num()\n",
	"  v5 = add.i32 v4, 50\n",
	"  call.void $rec(i32 v5)\n",
	"  br b6\n",
	"b6:\n",
	"  v6 = call.i32 $dump()\n",
	"  ret v6\n",
	"}\n",
	NULL
};

/* N7b: the region inside has an if value and a proc_bind; the outer region uses a register of its own too. */
static const char *const n7b_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  omp parallel r0 parent - blocks [b1,b5) slots [s0,s0) vregs [v4,v5) nthreads - if - flags 0\n",
	"  omp parallel r1 parent r0 blocks [b2,b4) slots [s0,s0) vregs [v5,v5) nthreads v1 if v2 flags 768\n",
	"b0:\n",
	"  v1 = const.i32 2\n",
	"  v2 = const.i32 1\n",
	"  v3 = const.i32 9\n",
	"  br b1\n",
	"b1:\n",
	"  v4 = add.i32 v3, 1\n",
	"  call.void $rec(i32 v4)\n",
	"  br b2\n",
	"b2:\n",
	"  br b3\n",
	"b3:\n",
	"  call.void $rec(i32 7)\n",
	"  br b4\n",
	"b4:\n",
	"  br b5\n",
	"b5:\n",
	"  v6 = call.i32 $dump()\n",
	"  ret v6\n",
	"}\n",
	NULL
};

static const char *const n7b_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"  slot s0 size 12 align 4 taken\n",
	"b0:\n",
	"  v1 = const.i32 2\n",
	"  v2 = const.i32 1\n",
	"  v3 = const.i32 9\n",
	"  br b1\n",
	"b1:\n",
	"  v7 = slotaddr s0\n",
	"  store.i32 [v7+0], v3 align 4\n",
	"  store.i32 [v7+4], v1 align 4\n",
	"  store.i32 [v7+8], v2 align 4\n",
	"  v8 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v8, i64 v7, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v6 = call.i32 $dump()\n",
	"  ret v6\n",
	"}\n",
	NULL
};

static const char *const n7b_region0_lines[] = {
	"func $main.region0 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  v4 = load.i32 [v1+0] align 4\n",
	"  v5 = load.i32 [v1+4] align 4\n",
	"  v6 = load.i32 [v1+8] align 4\n",
	"  br b1\n",
	"b1:\n",
	"  v3 = add.i32 v4, 1\n",
	"  call.void $rec(i32 v3)\n",
	"  br b2\n",
	"b2:\n",
	"  v7 = icmp.eq.i32 v6, 0\n",
	"  v8 = or.i32 v7, 768\n",
	"  v9 = globaladdr $main.region0.region1\n",
	"  call.void $__zomp_fork(i64 v9, i64 0, i32 v5, i32 v8)\n",
	"  br b3\n",
	"b3:\n",
	"  br b4\n",
	"b4:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* N11: a region of one block whose own slot is its only change to the function. */
static const char *const n11_input[] = {
	N_HEAD,
	"func $main global () -> i32 {\n",
	"  slot s0 size 4 align 4 local \"x\"\n",
	"  omp parallel r0 parent - blocks [b1,b2) slots [s0,s1) vregs [v1,v3) nthreads - if - flags 0\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v1 = slotaddr s0\n",
	"  store.i32 [v1+0], 5 align 4\n",
	"  v2 = load.i32 [v1+0] align 4\n",
	"  call.void $rec(i32 v2)\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = call.i32 $dump()\n",
	"  ret v3\n",
	"}\n",
	NULL
};

static const char *const n11_parent_lines[] = {
	"func $main global () -> i32 {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  v4 = globaladdr $main.region0\n",
	"  call.void $__zomp_fork(i64 v4, i64 0, i32 0, i32 0)\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = call.i32 $dump()\n",
	"  ret v3\n",
	"}\n",
	NULL
};

/* The logs of the N cases: before outlining (and outlined in a team of 1), and outlined in a team of 4. */
static const unsigned char n1_one_bytes[] = { 1, 100, 205, 30 };
static const unsigned char n1_team4_bytes[] = { 4, 100, 205, 30, 20, 100, 205, 30, 36, 100, 205, 30, 52, 100, 205, 30 };
static const unsigned char n2_one_bytes[] = { 10, 11, 12 };
static const unsigned char n2_team4_bytes[] = { 10, 26, 42, 58, 11, 27, 43, 59, 12, 28, 44, 60 };
static const unsigned char n3_one_bytes[] = { 1, 2, 3 };
static const unsigned char n3_team4_bytes[] = { 1, 2, 1, 2, 1, 2, 1, 2, 3, 3, 3, 3 };
static const unsigned char n5_a_one_bytes[] = { 10, 20 };
static const unsigned char n5_a_team4_bytes[] = { 10, 11, 12, 13, 20 };
static const unsigned char n5_b_one_bytes[] = { 10, 30 };
static const unsigned char n5_b_team4_bytes[] = { 10, 11, 12, 13, 30 };
static const unsigned char n5_c_one_bytes[] = { 10, 40 };
static const unsigned char n5_c_team4_bytes[] = { 10, 11, 12, 13, 40 };
static const unsigned char n6_one_bytes[] = { 1, 100 };
static const unsigned char n6_team4_bytes[] = { 1, 2, 3, 4, 100, 101, 102, 103 };
static const unsigned char n7_one_bytes[] = { 1 };
static const unsigned char n7_team4_bytes[] = { 1, 1, 1, 1 };
static const unsigned char n7b_one_bytes[] = { 10, 7 };
static const unsigned char n7b_team4_bytes[] = { 10, 7, 10, 7, 10, 7, 10, 7 };
static const unsigned char n11_one_bytes[] = { 5 };
static const unsigned char n11_team4_bytes[] = { 5, 5, 5, 5 };
static const unsigned char n8_one_bytes[] = { 0, 100, 50 };
static const unsigned char n8_team4_bytes[] = { 0, 100, 50, 1, 100, 51, 2, 100, 52, 3, 100, 53 };

/* The child's expected text of N6: the same attributes as the function it came from, no keep. */
static const char *const n6_g_child_lines[] = {
	"func $g.region0 local discardable section \".text.omp\" (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = copy.i32 v2\n",
	"  v4 = add.i32 v3, 1\n",
	"  call.void $rec(i32 v4)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

static const char *const n6_k_child_lines[] = {
	"func $kept.region1 local (i64 v1, i32 v2) -> void {\n",
	"b0:\n",
	"  br b1\n",
	"b1:\n",
	"  br b2\n",
	"b2:\n",
	"  v3 = copy.i32 v2\n",
	"  v4 = add.i32 v3, 100\n",
	"  call.void $rec(i32 v4)\n",
	"  br b3\n",
	"b3:\n",
	"  ret\n",
	"}\n",
	NULL
};

/* Static functions. */
static void join_lines(char *out, size_t size, const char *const *lines);
static void strip_regions(char *out, size_t size, const char *in);
static void fixture_open_empty(struct fixture *f, const struct zc_target *target);
static int fixture_open(struct fixture *f, const struct zc_target *target, const char *text);
static void fixture_close(struct fixture *f);
static int fixture_outline(struct fixture *f, struct om_outline_report *report);
static void expect_verified(struct fixture *f);
static const struct ir_func *func_named(struct fixture *f, const char *name);
static void expect_func(struct fixture *f, const char *name, const char *const *lines);
static void run_module(struct fixture *f, unsigned team, const struct expected_run *expected);
static void run_program(const char *const *input, int outline, unsigned team, const struct expected_run *expected);
static void run_module_log(struct fixture *f, unsigned team, const struct expected_log *expected);
static void run_program_log(const char *const *input, int outline, unsigned team, const struct expected_log *expected);
static void run_three_log(const char *const *input, const struct expected_log *before, const struct expected_log *team1, const struct expected_log *team4);
static void expect_regions_empty(struct fixture *f, const char *name);
static void print_module(struct fixture *f, struct zc_buf *out);
static int outline_text(const char *const *input, struct zc_buf *out);
static unsigned count_text(const char *text, const char *needle);
static void run_three(const char *const *input, const struct expected_run *before, const struct expected_run *team1, const struct expected_run *team4);
static void expect_field(const struct om_outline_report *r, unsigned region, unsigned field, const char *slot_name, ir_vreg vreg, int by_address, uint32_t slot);
static void check_case_b(const char *const *input, const char *const *parent, const struct expected_run *before, const struct expected_run *team1, const struct expected_run *team4);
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
 * Copies the text without its lines that describe an OpenMP region, which
 * leaves the program the region's code is a part of, run in sequence.
 */
static void
strip_regions(
	char *out,
	size_t size,
	const char *in)
{
	const char *line;
	const char *end;
	size_t used;
	size_t length;

	/* Each line in turn, except the ones that begin an "omp" description. */
	used = 0;
	out[0] = '\0';
	line = in;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		else
			end++;

		length = (size_t)(end - line);
		if (strncmp(line, "  omp parallel", 14) != 0) {
			CHECK(used + length + 1 <= size);
			if (used + length + 1 > size)
				break;

			memcpy(out + used, line, length);
			used += length;
			out[used] = '\0';
		}

		line = end;
	}
}

/*
 * Opens a module for target and the memory stream the diagnostics go to,
 * with no function.
 */
static void
fixture_open_empty(
	struct fixture *f,
	const struct zc_target *target)
{
	/* The diagnostics go to memory. */
	f->log_text = NULL;
	f->log_size = 0;
	f->log = open_memstream(&f->log_text, &f->log_size);
	CHECK(f->log != NULL);
	zc_diag_init(&f->diag, "test_om_outline", f->log);
	ir_module_init(&f->module, target, &f->diag);
}

/*
 * Opens a module from text and checks that it reads and verifies; returns 1
 * when it did.  The module is open (and to be closed) either way.
 */
static int
fixture_open(
	struct fixture *f,
	const struct zc_target *target,
	const char *text)
{
	int parsed;
	int verified;

	fixture_open_empty(f, target);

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
 * Outlines the module and checks that the result verifies; returns 1 when
 * it does.
 */
static int
fixture_outline(
	struct fixture *f,
	struct om_outline_report *report)
{
	int status;
	int verified;

	status = om_outline_run(&f->module, report);
	CHECK_I64(status, 0);
	verified = ir_verify(&f->module, &f->diag);
	CHECK_I64(verified, 0);
	if (verified != 0) {
		fflush(f->log);
		printf("  diagnostics: %s\n", f->log_text);
		return 0;
	}

	return status == 0;
}

/*
 * Checks that the module passes ir_verify.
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
 * Returns the body of the function named name, or NULL.
 */
static const struct ir_func *
func_named(
	struct fixture *f,
	const char *name)
{
	uint32_t number;

	number = ir_symbol_find(&f->module, name);
	if (number == IR_NONE)
		return NULL;

	return ir_symbol_at(&f->module, number)->func;
}

/*
 * Checks that the printed text of the function named name is the expected
 * lines.
 */
static void
expect_func(
	struct fixture *f,
	const char *name,
	const char *const *lines)
{
	struct zc_buf out;
	char expected[TEXT_SIZE];
	const struct ir_func *func;
	unsigned long before;

	before = check_failures;
	func = func_named(f, name);
	CHECK(func != NULL);
	if (func == NULL)
		return;

	join_lines(expected, sizeof(expected), lines);
	zc_buf_init(&out);
	ir_print_func(&f->module, func, &out);
	zc_buf_putc(&out, '\0');
	CHECK_STR((const char *)out.data, expected);
	if (check_failures != before)
		printf("  function %s, actual text:\n%s\n", name, (const char *)out.data);

	zc_buf_free(&out);
}

/*
 * Runs the module in the interpreter with a team and checks the exit code
 * and the output.
 */
static void
run_module(
	struct fixture *f,
	unsigned team,
	const struct expected_run *expected)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	char output[256];
	int ran;

	/* Runs it. */
	ir_interp_options_init(&options);
	options.omp_team = team;
	memset(&result, 0, sizeof(result));
	zc_buf_init(&result.output);
	ran = ir_interp_run(&f->module, &options, &result);
	CHECK_I64(ran, 0);
	if (ran == 0) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, expected->code);

		/* The output as a string. */
		CHECK(result.output.length < sizeof(output));
		memset(output, 0, sizeof(output));
		if (result.output.length < sizeof(output) && result.output.length > 0)
			memcpy(output, result.output.data, result.output.length);

		CHECK_STR(output, expected->output);
		if (result.status != IR_INTERP_EXIT)
			printf("  status: %d message: %s\n", (int)result.status, result.message);
	}

	ir_interp_result_free(&result);
}

/*
 * Reads a program, outlines it when outline is 1 (otherwise the region lines
 * are left out and the program runs in sequence), and runs it with a team.
 */
static void
run_program(
	const char *const *input,
	int outline,
	unsigned team,
	const struct expected_run *expected)
{
	struct fixture f;
	char text[TEXT_SIZE];
	char stripped[TEXT_SIZE];
	int ready;

	join_lines(text, sizeof(text), input);
	if (!outline) {
		strip_regions(stripped, sizeof(stripped), text);
		ready = fixture_open(&f, &zc_target_x86_64, stripped);
	} else {
		ready = fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL);
	}

	if (ready)
		run_module(&f, team, expected);

	fixture_close(&f);
}

/*
 * Runs a program three ways: without the regions in a team of 1, outlined in
 * a team of 1, and outlined in a team of 4.
 */
static void
run_three(
	const char *const *input,
	const struct expected_run *before,
	const struct expected_run *team1,
	const struct expected_run *team4)
{
	run_program(input, 0, 1, before);
	run_program(input, 1, 1, team1);
	run_program(input, 1, 4, team4);
}

/*
 * Runs the module in the interpreter with a team and checks that it ran to
 * the end, that the log it printed is the expected bytes and that the exit
 * code is their count.
 */
static void
run_module_log(
	struct fixture *f,
	unsigned team,
	const struct expected_log *expected)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	int ran;

	/* Runs it. */
	ir_interp_options_init(&options);
	options.omp_team = team;
	memset(&result, 0, sizeof(result));
	zc_buf_init(&result.output);
	ran = ir_interp_run(&f->module, &options, &result);
	CHECK_I64(ran, 0);
	if (ran == 0) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, (long)expected->length);
		CHECK_U64(result.output.length, expected->length);
		if (result.output.length == expected->length && expected->length > 0)
			CHECK_MEM(result.output.data, expected->bytes, expected->length);

		if (result.status != IR_INTERP_EXIT)
			printf("  status: %d message: %s\n", (int)result.status, result.message);
	}

	ir_interp_result_free(&result);
}

/*
 * Reads a program, outlines it when outline is 1 (otherwise the region lines
 * are left out), and runs it with a team against the expected log.
 */
static void
run_program_log(
	const char *const *input,
	int outline,
	unsigned team,
	const struct expected_log *expected)
{
	struct fixture f;
	char text[TEXT_SIZE];
	char stripped[TEXT_SIZE];
	int ready;

	join_lines(text, sizeof(text), input);
	if (!outline) {
		strip_regions(stripped, sizeof(stripped), text);
		ready = fixture_open(&f, &zc_target_x86_64, stripped);
	} else {
		ready = fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL);
	}

	if (ready)
		run_module_log(&f, team, expected);

	fixture_close(&f);
}

/*
 * Runs a program three ways: without the regions in a team of 1, outlined in
 * a team of 1, and outlined in a team of 4.
 */
static void
run_three_log(
	const char *const *input,
	const struct expected_log *before,
	const struct expected_log *team1,
	const struct expected_log *team4)
{
	run_program_log(input, 0, 1, before);
	run_program_log(input, 1, 1, team1);
	run_program_log(input, 1, 4, team4);
}

/*
 * Checks that the function named name has no region description left.
 */
static void
expect_regions_empty(
	struct fixture *f,
	const char *name)
{
	const struct ir_func *func;

	func = func_named(f, name);
	CHECK(func != NULL);
	if (func != NULL)
		CHECK_U64(func->omp_regions.count, 0);
}

/*
 * Appends the printed text of the whole module to out (which the caller
 * has initialized).
 */
static void
print_module(
	struct fixture *f,
	struct zc_buf *out)
{
	ir_print(&f->module, out);
	zc_buf_putc(out, '\0');
}

/*
 * Reads the program, outlines it and appends the printed text of the whole
 * module to out (NUL-terminated); returns 1 when it worked.
 */
static int
outline_text(
	const char *const *input,
	struct zc_buf *out)
{
	struct fixture f;
	char text[TEXT_SIZE];
	int done;

	join_lines(text, sizeof(text), input);
	done = fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL);
	if (done)
		print_module(&f, out);

	fixture_close(&f);
	return done;
}

/*
 * Returns how many times needle is in text.
 */
static unsigned
count_text(
	const char *text,
	const char *needle)
{
	unsigned count;

	count = 0;
	while ((text = strstr(text, needle)) != NULL) {
		count++;
		text += strlen(needle);
	}

	return count;
}

/*
 * Checks one field of the report.
 */
static void
expect_field(
	const struct om_outline_report *r,
	unsigned region,
	unsigned field,
	const char *slot_name,
	ir_vreg vreg,
	int by_address,
	uint32_t slot)
{
	const struct om_outline_region *entry;
	const struct om_outline_field *item;

	CHECK(region < r->regions.count);
	if (region >= r->regions.count)
		return;

	entry = zc_vec_at(&r->regions, region);
	CHECK(field < entry->fields.count);
	if (field >= entry->fields.count)
		return;

	item = zc_vec_at(&entry->fields, field);
	if (slot_name == NULL)
		CHECK(item->slot_name == NULL);
	else if (item->slot_name == NULL)
		CHECK(0);
	else
		CHECK_STR(item->slot_name, slot_name);

	CHECK_U64(item->vreg, vreg);
	CHECK_I64(item->by_address, by_address);
	CHECK_U64(item->slot, slot);
}

/*
 * Reads a B-shaped program, outlines it, and checks the parent's text; then
 * runs it three ways.
 */
static void
check_case_b(
	const char *const *input,
	const char *const *parent,
	const struct expected_run *before,
	const struct expected_run *team1,
	const struct expected_run *team4)
{
	struct fixture f;
	char text[TEXT_SIZE];

	join_lines(text, sizeof(text), input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL))
		expect_func(&f, "main", parent);

	fixture_close(&f);
	run_three(input, before, team1, team4);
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
	struct ir_omp_region *region;
	struct om_region_options o;
	char buffer[512];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t used;
	uint32_t outer;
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

		/* Every case is built with the API. */
		memset(&o, 0, sizeof(o));
		fixture_open_empty(&f, &zc_target_x86_64);
		func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_VOID, NULL, 0);
		ir_builder_init(&b, &f.module, func);
		ir_builder_set_block(&b, ir_block_new(func));
		switch (which) {
		case ABORT_END_OUTER_FIRST:
			outer = om_region_begin(&b, IR_OMP_PARALLEL, &o);
			om_region_begin(&b, IR_OMP_PARALLEL, &o);
			om_region_end(&b, outer);
			break;
		case ABORT_END_TWICE:
			outer = om_region_begin(&b, IR_OMP_PARALLEL, &o);
			om_region_end(&b, outer);
			om_region_end(&b, outer);
			break;
		case ABORT_END_OUT_OF_RANGE:
			om_region_begin(&b, IR_OMP_PARALLEL, &o);
			om_region_end(&b, 5);
			break;
		case ABORT_BEGIN_TASK:
			om_region_begin(&b, IR_OMP_TASK, &o);
			break;
		case ABORT_BEGIN_I64_IF:
			o.if_value = ir_opd_vreg(ir_vreg_new(func, IR_I64));
			om_region_begin(&b, IR_OMP_PARALLEL, &o);
			break;
		case ABORT_BEGIN_NO_OPTIONS:
			om_region_begin(&b, IR_OMP_PARALLEL, NULL);
			break;
		case ABORT_BEGIN_BLOCK_OPERAND:
			o.num_threads = ir_opd_block(0);
			om_region_begin(&b, IR_OMP_PARALLEL, &o);
			break;
		case ABORT_BROKEN_REGION:
			/* A description whose exit block does not exist. */
			ir_emit_ret(&b, ir_opd_none());
			region = zc_vec_push(&func->omp_regions);
			region->kind = IR_OMP_PARALLEL;
			region->parent = IR_NONE;
			region->block_begin = 0;
			region->block_end = 9;
			region->slot_begin = 0;
			region->slot_end = 0;
			region->vreg_begin = 1;
			region->vreg_end = 1;
			zc_vec_init(&region->copies, sizeof(struct ir_omp_copy));
			om_outline_run(&f.module, NULL);
			break;
		case ABORT_COPIES:
			/* A region that holds a copy the front end never makes in a parallel region (the verifier is not asked first). */
			outer = om_region_begin(&b, IR_OMP_PARALLEL, &o);
			om_region_end(&b, outer);
			ir_emit_ret(&b, ir_opd_none());
			region = zc_vec_at(&func->omp_regions, 0);
			zc_vec_push(&region->copies);
			om_outline_run(&f.module, NULL);
			break;
		default:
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
	static const struct expected_run b_before = { 12, "" };
	static const struct expected_run b_team4 = { 108, "" };
	static const struct expected_run d2_team4 = { 34, "" };
	static const struct expected_run c1_team1 = { 553, "" };
	static const struct expected_run c1_team4 = { 2212, "" };
	static const struct expected_run c2_run = { 77, "" };
	static const struct expected_run d5_one = { 3, "" };
	static const struct expected_run d5_three = { 9, "" };
	static const struct expected_run e1_one = { 0, "0a0" };
	static const struct expected_run e1_team4 = { 0, "0a01b12c23d3" };
	static const struct expected_run e2_one = { 0, "A" };
	static const struct expected_run e2_team4 = { 0, "AAAA" };
	static const struct expected_run f1_one = { 0, "ABC" };
	static const struct expected_run f1_team4 = { 0, "AAAABBBBCCCC" };
	static const struct expected_run g1_one = { 0, "AB" };
	static const struct expected_run g1_team4 = { 0, "AAAABBBB" };
	static const struct expected_run seven = { 7, "" };
	static const struct expected_run c3_run = { 10, "" };
	static const struct expected_run s1_one = { 10, "" };
	static const struct expected_run s1_team4 = { 60, "" };
	struct expected_log n1_log_one, n1_log_four, n2_log_one, n2_log_four, n3_log_one, n3_log_four;
	struct expected_log n5_log_one, n5_log_four, n6_log_one, n6_log_four, n7_log_one, n7_log_four;
	struct expected_log n8_log_one, n8_log_four, n7b_log_one, n7b_log_four, n11_log_one, n11_log_four;
	struct fixture f;
	struct fixture g;
	struct om_outline_report report;
	struct ir_func *func;
	struct ir_builder b;
	struct ir_omp_region *region;
	struct om_region_options o;
	const struct om_outline_region *entry;
	const struct ir_symbol *symbol;
	const struct ir_func *child;
	const struct ir_inst *inst;
	struct zc_buf before_text;
	struct zc_buf after_text;
	char text[TEXT_SIZE];
	char stripped[TEXT_SIZE];
	struct zc_buf child_text;
	uint32_t number;
	uint32_t inner;
	uint32_t symbols_before;
	unsigned i;
	int status;

	/*
	 * Case A1.  Expected by hand: the function has registers v1 and v2 and
	 * a slot s0 when the region begins, so the next register is v3 (the
	 * begin is vreg_count + 1 = 3, not 2), the next slot 1 and the next
	 * block 1 (the entry is made after the numbers are taken).  The ends
	 * are open (IR_NONE), the entry block 0 branches to block 1, and the
	 * builder is at block 1.
	 */
	fixture_open_empty(&f, &zc_target_x86_64);
	func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_I32, NULL, 0);
	ir_builder_init(&b, &f.module, func);
	ir_builder_set_block(&b, ir_block_new(func));
	ir_vreg_new(func, IR_I32);
	ir_vreg_new(func, IR_I32);
	ir_slot_new(func, 4, 4, "s");
	memset(&o, 0, sizeof(o));
	o.num_threads = ir_opd_imm(4);
	o.flags = 0x300;
	number = om_region_begin(&b, IR_OMP_PARALLEL, &o);
	CHECK_U64(number, 0);
	CHECK_U64(func->omp_regions.count, 1);
	region = zc_vec_at(&func->omp_regions, 0);
	CHECK_I64(region->kind, IR_OMP_PARALLEL);
	CHECK_U64(region->parent, IR_NONE);
	CHECK_U64(region->block_begin, 1);
	CHECK_U64(region->slot_begin, 1);
	CHECK_U64(region->vreg_begin, 3);
	CHECK_U64(region->block_end, IR_NONE);
	CHECK_U64(region->slot_end, IR_NONE);
	CHECK_U64(region->vreg_end, IR_NONE);
	CHECK_I64(region->num_threads.kind, IR_OPD_IMM);
	CHECK_U64(region->num_threads.u.imm, 4);
	CHECK_I64(region->if_value.kind, IR_OPD_NONE);
	CHECK_U64(region->flags, 0x300);
	CHECK_U64(region->copies.count, 0);
	CHECK_U64(region->copies.item_size, sizeof(struct ir_omp_copy));
	CHECK(b.block != NULL);
	CHECK_U64(b.block->index, 1);
	inst = ir_block_terminator(ir_block_at(func, 0));
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_I64(inst->op, IR_BR);
		CHECK_I64(inst->a[0].kind, IR_OPD_BLOCK);
		CHECK_U64(inst->a[0].u.block, 1);
	}

	/*
	 * Case A2.  Expected by hand: after another slot (2 slots) and two
	 * registers v3 and v4 (4 registers), the inner region begins at block
	 * 2 (blocks 0 and 1 exist), slot 2 and register 5; it is the second
	 * description, inside the first.
	 */
	ir_slot_new(func, 4, 4, "t");
	ir_vreg_new(func, IR_I32);
	ir_vreg_new(func, IR_I32);
	inner = om_region_begin(&b, IR_OMP_PARALLEL, &o);
	CHECK_U64(inner, 1);
	region = zc_vec_at(&func->omp_regions, 1);
	CHECK_U64(region->parent, 0);
	CHECK_U64(region->block_begin, 2);
	CHECK_U64(region->slot_begin, 2);
	CHECK_U64(region->vreg_begin, 5);

	/*
	 * Case A3.  Expected by hand: one more register v5 inside; the inner
	 * exit is block 3 (blocks 0 to 2 exist), the ends are slot 2 and
	 * register 6; the outer exit is block 4 with the same slot and
	 * register ends.  The function then returns and verifies.
	 */
	ir_vreg_new(func, IR_I32);
	om_region_end(&b, inner);
	region = zc_vec_at(&func->omp_regions, 1);
	CHECK_U64(region->block_end, 3);
	CHECK_U64(region->slot_end, 2);
	CHECK_U64(region->vreg_end, 6);
	CHECK_U64(b.block->index, 3);
	om_region_end(&b, 0);
	region = zc_vec_at(&func->omp_regions, 0);
	CHECK_U64(region->block_end, 4);
	CHECK_U64(region->slot_end, 2);
	CHECK_U64(region->vreg_end, 6);
	CHECK_U64(b.block->index, 4);
	ir_emit_ret(&b, ir_opd_imm(0));
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case A4.  Expected by hand: after a return the builder has no block;
	 * the begin first makes block 1, which is then the block that branches
	 * to the entry, so the entry is block 2 and the region begins at block
	 * 2.
	 */
	fixture_open_empty(&f, &zc_target_x86_64);
	func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_I32, NULL, 0);
	ir_builder_init(&b, &f.module, func);
	ir_builder_set_block(&b, ir_block_new(func));
	ir_emit_ret(&b, ir_opd_imm(1));
	CHECK(b.block == NULL);
	memset(&o, 0, sizeof(o));
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	region = zc_vec_at(&func->omp_regions, 0);
	CHECK_U64(region->block_begin, 2);
	CHECK_U64(ir_block_count(func), 3);
	CHECK_U64(b.block->index, 2);
	inst = ir_block_terminator(ir_block_at(func, 1));
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_I64(inst->op, IR_BR);
		CHECK_U64(inst->a[0].u.block, 2);
	}

	/* The region is ended and closed with a return. */
	om_region_end(&b, 0);
	ir_emit_ret(&b, ir_opd_imm(0));
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case A5.  Expected by hand: the region's entry block 1 ends with
	 * unreachable, so the builder has no block at the end; the end makes
	 * block 2, which branches to the exit, block 3.
	 */
	fixture_open_empty(&f, &zc_target_x86_64);
	func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_I32, NULL, 0);
	ir_builder_init(&b, &f.module, func);
	ir_builder_set_block(&b, ir_block_new(func));
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	ir_emit_unreachable(&b);
	CHECK(b.block == NULL);
	om_region_end(&b, 0);
	region = zc_vec_at(&func->omp_regions, 0);
	CHECK_U64(region->block_end, 3);
	CHECK_U64(ir_block_count(func), 4);
	inst = ir_block_terminator(ir_block_at(func, 2));
	CHECK(inst != NULL);
	if (inst != NULL) {
		CHECK_I64(inst->op, IR_BR);
		CHECK_U64(inst->a[0].u.block, 3);
	}

	ir_emit_ret(&b, ir_opd_imm(0));
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case A2b.  Expected by hand: a region begun while another is open
	 * is inside the innermost open one: the third (index 2) is inside the
	 * second, a fourth begun after the third ended is inside the second
	 * again, and one begun after the second ended is inside the first.
	 */
	fixture_open_empty(&f, &zc_target_x86_64);
	func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_I32, NULL, 0);
	ir_builder_init(&b, &f.module, func);
	ir_builder_set_block(&b, ir_block_new(func));
	memset(&o, 0, sizeof(o));
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	om_region_end(&b, 2);
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	om_region_end(&b, 3);
	om_region_end(&b, 1);
	om_region_begin(&b, IR_OMP_PARALLEL, &o);
	om_region_end(&b, 4);
	om_region_end(&b, 0);
	ir_emit_ret(&b, ir_opd_imm(0));
	CHECK_U64(func->omp_regions.count, 5);
	region = zc_vec_at(&func->omp_regions, 1);
	CHECK_U64(region->parent, 0);
	region = zc_vec_at(&func->omp_regions, 2);
	CHECK_U64(region->parent, 1);
	region = zc_vec_at(&func->omp_regions, 3);
	CHECK_U64(region->parent, 1);
	region = zc_vec_at(&func->omp_regions, 4);
	CHECK_U64(region->parent, 0);
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case A6.  Expected by hand: the internal errors of the builders stop
	 * the program with the message of the table.
	 */
	CHECK(child_aborts(ABORT_END_OUTER_FIRST, "OpenMP regions closed out of order"));
	CHECK(child_aborts(ABORT_END_TWICE, "OpenMP regions closed out of order"));
	CHECK(child_aborts(ABORT_END_OUT_OF_RANGE, "OpenMP regions closed out of order"));
	CHECK(child_aborts(ABORT_BEGIN_TASK, "OpenMP task regions are not supported yet"));
	CHECK(child_aborts(ABORT_BEGIN_I64_IF, "OpenMP region description is malformed"));
	CHECK(child_aborts(ABORT_BEGIN_NO_OPTIONS, "OpenMP region description is malformed"));
	CHECK(child_aborts(ABORT_BEGIN_BLOCK_OPERAND, "OpenMP region description is malformed"));

	/*
	 * Case B.  Expected by hand: thread t writes out[t] = 10 t + 5 + 7;
	 * team 1 and the program without the region give 12; a team of 4 gives
	 * 12 + 22 + 32 + 42 = 108.  The fields are the address of s0 (offset
	 * 0, 8 bytes) and the value of v2 (offset 8, 4 bytes), the context 16
	 * bytes aligned to 8; the private slot "p" is not a field.
	 */
	join_lines(text, sizeof(text), b_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			expect_func(&f, "main", b_parent_lines);
			expect_func(&f, "main.region0", b_child_lines);
			CHECK_U64(report.regions.count, 1);
			if (report.regions.count == 1) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_STR(entry->child_name, "main.region0");
				CHECK_U64(entry->fields.count, 2);
			}

			expect_field(&report, 0, 0, "a", 0, 1, 0);
			expect_field(&report, 0, 1, NULL, 2, 0, IR_NONE);

			/* The child's symbol and the module's flags. */
			number = ir_symbol_find(&f.module, "main.region0");
			CHECK(number != IR_NONE);
			if (number != IR_NONE) {
				symbol = ir_symbol_at(&f.module, number);
				CHECK_I64(symbol->kind, IR_SYM_FUNCTION);
				CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
				CHECK_I64(symbol->defined, 1);
				CHECK_I64(symbol->keep, 0);
				CHECK_I64(symbol->func->calls_alloca, 0);
			}

			child = func_named(&f, "main");
			CHECK(child != NULL);
			if (child != NULL)
				CHECK_U64(child->omp_regions.count, 0);

			CHECK_I64(f.module.omp_runtime_used, 1);
			CHECK(ir_symbol_find(&f.module, "__zomp_abi_v1.ref") != IR_NONE);
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	run_three(b_input, &b_before, &b_before, &b_team4);

	/*
	 * Case C1.  Expected by hand: the fields follow the first use: v1 (i8,
	 * offset 0), the address of s0 (pointer, 8), v3 (i32, 16), v2 (i64,
	 * 24) and v4 (f64, 32); the context is 40 bytes aligned to 8; the
	 * private slot is not a field.  Each thread writes 3 + 9 + 500 + 40 +
	 * 1 = 553, so a team of 1 gives 553 and a team of 4 gives 4 * 553 =
	 * 2212.
	 */
	join_lines(text, sizeof(text), c1_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			expect_func(&f, "main", c1_parent_lines);
			expect_func(&f, "main.region0", c1_child_lines);
			CHECK_U64(report.regions.count, 1);
			if (report.regions.count == 1) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_U64(entry->fields.count, 5);
			}

			expect_field(&report, 0, 0, NULL, 1, 0, IR_NONE);
			expect_field(&report, 0, 1, "x", 0, 1, 0);
			expect_field(&report, 0, 2, NULL, 3, 0, IR_NONE);
			expect_field(&report, 0, 3, NULL, 2, 0, IR_NONE);
			expect_field(&report, 0, 4, NULL, 4, 0, IR_NONE);
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	run_three(c1_input, &c1_team1, &c1_team1, &c1_team4);

	/*
	 * Case C2.  Expected by hand: a region that uses nothing from outside
	 * has no context: the parent makes no slot, the fork gets the integer
	 * 0 as the context, and the child's entry only branches.  Every thread
	 * writes 77.
	 */
	join_lines(text, sizeof(text), c2_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			expect_func(&f, "main", c2_parent_lines);
			expect_func(&f, "main.region0", c2_child_lines);
			CHECK_U64(report.regions.count, 1);
			if (report.regions.count == 1) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_U64(entry->fields.count, 0);
			}
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	run_three(c2_input, &c2_run, &c2_run, &c2_run);

	/*
	 * Case D1.  Expected by hand: no num_threads and no if clause and no
	 * proc_bind: the fork gets 0 and 0.
	 */
	check_case_b(b_input, d1_parent_lines, &b_before, &b_before, &b_team4);

	/*
	 * Case D2.  Expected from [OMP52] 10.1.2 (the num_threads clause) and
	 * 10.1.4 (proc_bind close, 3, in bits 8 to 11 = 768): the fork gets 2
	 * and 768; a team of 4 runs two threads, so the sum is 12 + 22 = 34.
	 */
	check_case_b(d2_input, d2_parent_lines, &b_before, &b_before, &d2_team4);

	/*
	 * Case D3.  Expected from [OMP52] 10.1.1 (an if clause that is false
	 * runs the region on one thread) and 10.1.4 (spread, 4, is 1024): the
	 * fork gets the serial bit 1 with 1024 = 1025; one thread runs, so the
	 * sum is 12 even in a team of 4.
	 */
	check_case_b(d3_input, d3_parent_lines, &b_before, &b_before, &b_before);

	/*
	 * Case D4.  Expected by hand: the flags 0x30100 hold the task bits
	 * 0x30000 (untied and mergeable) and proc_bind 0x100, and only the
	 * proc_bind bits go to the fork: 256.  The if value 1 does not set the
	 * serial bit.
	 */
	check_case_b(d4_input, d4_parent_lines, &b_before, &b_before, &b_team4);

	/*
	 * Case D5.  Expected from [OMP52] 10.1.1: the if value register 0 is a
	 * team of 1 (the fork flag is the comparison with 0, ored with 768),
	 * the value 1 uses the number of threads from the clause, 3.  Each
	 * thread writes 3, so one thread gives 3 and three threads give 9.
	 */
	check_case_b(d5_input_0, d5_parent_0, &d5_one, &d5_one, &d5_one);
	check_case_b(d5_input_1, d5_parent_1, &d5_one, &d5_one, &d5_three);

	/*
	 * Case E1.  Expected by hand: each thread prints its number as a digit
	 * from the region's own call, then a letter from the function the
	 * region calls (97 + number), then the digit again from the region's
	 * second block; one thread prints "0a0" and four threads in order
	 * print "0a0" "1b1" "2c2" "3d3".  The region's calls are the thread
	 * number argument; the function's call is kept.
	 */
	join_lines(text, sizeof(text), e1_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main", e1_parent_lines);
		expect_func(&f, "main.region0", e1_child_lines);
		expect_func(&f, "h", e1_h_lines);
	}

	fixture_close(&f);
	run_three(e1_input, &e1_one, &e1_one, &e1_team4);

	/*
	 * Case E2.  Expected by hand: a module that does not name
	 * __zomp_thread_num leaves the child's calls as they are, and makes no
	 * such symbol; every thread prints "A".
	 */
	join_lines(text, sizeof(text), e2_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main.region0", e2_child_lines);
		CHECK_U64(ir_symbol_find(&f.module, "__zomp_thread_num"), IR_NONE);
	}

	fixture_close(&f);
	run_three(e2_input, &e2_one, &e2_one, &e2_team4);

	/*
	 * Case F1.  Expected by hand: the child of $fa has an alloca of its
	 * own, so calls_alloca is 1 (whatever the parent has); $fb has an
	 * alloca only outside its region, so the child's is 0; $fc has stack
	 * save and restore in the region and no alloca, so the child's is 1
	 * and the module verifies.  The children are named in the order of the
	 * functions: fa.region0, fb.region1, fc.region2.  Each region prints
	 * its letter once per thread.
	 */
	join_lines(text, sizeof(text), f1_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "fa", f1_fa_lines);
		expect_func(&f, "fb", f1_fb_lines);
		expect_func(&f, "fc", f1_fc_lines);
		child = func_named(&f, "fa.region0");
		CHECK(child != NULL);
		if (child != NULL)
			CHECK_I64(child->calls_alloca, 1);

		child = func_named(&f, "fb.region1");
		CHECK(child != NULL);
		if (child != NULL)
			CHECK_I64(child->calls_alloca, 0);

		child = func_named(&f, "fc.region2");
		CHECK(child != NULL);
		if (child != NULL)
			CHECK_I64(child->calls_alloca, 1);
	}

	fixture_close(&f);
	run_three(f1_input, &f1_one, &f1_one, &f1_team4);

	/*
	 * Case G1.  Expected by hand: the regions are outlined in the order of
	 * their first block, not of their descriptions: the one at blocks 1 to
	 * 3 (prints "A") is main.region0 and the one at blocks 4 to 6 (prints
	 * "B" from the value 66) is main.region1.  The report is in that
	 * order, and the second region has the register v1 as its one field.
	 */
	join_lines(text, sizeof(text), g1_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			expect_func(&f, "main", g1_parent_lines);
			CHECK_U64(report.regions.count, 2);
			if (report.regions.count == 2) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_STR(entry->child_name, "main.region0");
				CHECK_U64(entry->fields.count, 0);
				entry = zc_vec_at(&report.regions, 1);
				CHECK_STR(entry->child_name, "main.region1");
				CHECK_U64(entry->fields.count, 1);
			}

			expect_field(&report, 1, 0, NULL, 1, 0, IR_NONE);
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	run_three(g1_input, &g1_one, &g1_one, &g1_team4);

	/*
	 * Case H1.  Expected by hand: a function that only has a barrier (no
	 * region) used the runtime, so outlining adds the internal kept object
	 * that refers to the runtime's ABI mark, and the program still runs
	 * and returns 7.
	 */
	fixture_open_empty(&f, &zc_target_x86_64);
	func = ir_func_new(&f.module, ir_symbol_get(&f.module, "main", IR_SYM_FUNCTION), IR_I32, NULL, 0);
	ir_builder_init(&b, &f.module, func);
	ir_builder_set_block(&b, ir_block_new(func));
	om_barrier(&b);
	ir_emit_ret(&b, ir_opd_imm(7));
	CHECK_U64(ir_symbol_find(&f.module, "__zomp_abi_v1.ref"), IR_NONE);
	status = om_outline_run(&f.module, NULL);
	CHECK_I64(status, 0);
	number = ir_symbol_find(&f.module, "__zomp_abi_v1.ref");
	CHECK(number != IR_NONE);
	if (number != IR_NONE) {
		symbol = ir_symbol_at(&f.module, number);
		CHECK_I64(symbol->kind, IR_SYM_OBJECT);
		CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
		CHECK_I64(symbol->keep, 1);
	}

	expect_verified(&f);
	run_module(&f, 0, &seven);
	run_module(&f, 4, &seven);
	fixture_close(&f);

	/*
	 * Case I1.  Expected by hand: a module with no region and no runtime
	 * use is not changed: the printed text is the same, the symbols are
	 * the same, and no ABI mark object is made.
	 */
	join_lines(text, sizeof(text), b_input);
	strip_regions(stripped, sizeof(stripped), text);
	if (fixture_open(&f, &zc_target_x86_64, stripped)) {
		symbols_before = ir_symbol_count(&f.module);
		zc_buf_init(&before_text);
		zc_buf_init(&after_text);
		ir_print(&f.module, &before_text);
		status = om_outline_run(&f.module, NULL);
		CHECK_I64(status, 0);
		ir_print(&f.module, &after_text);
		CHECK_U64(before_text.length, after_text.length);
		if (before_text.length == after_text.length && before_text.length > 0)
			CHECK_MEM(before_text.data, after_text.data, before_text.length);

		CHECK_U64(ir_symbol_count(&f.module), symbols_before);
		CHECK_I64(f.module.omp_runtime_used, 0);
		CHECK_U64(ir_symbol_find(&f.module, "__zomp_abi_v1.ref"), IR_NONE);
		zc_buf_free(&before_text);
		zc_buf_free(&after_text);
	}

	fixture_close(&f);

	/*
	 * Case J1.  Expected by hand: the report is optional; without one the
	 * module is outlined exactly the same (the printed text is equal), and
	 * a report that is initialized and freed with nothing outlined has
	 * nothing to leak (the sanitizers check).
	 */
	zc_buf_init(&before_text);
	zc_buf_init(&after_text);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report))
			ir_print(&f.module, &before_text);

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	if (fixture_open(&g, &zc_target_x86_64, text) && fixture_outline(&g, NULL))
		ir_print(&g.module, &after_text);

	fixture_close(&g);
	CHECK(before_text.length > 0);
	CHECK_U64(before_text.length, after_text.length);
	if (before_text.length == after_text.length && before_text.length > 0)
		CHECK_MEM(before_text.data, after_text.data, before_text.length);

	zc_buf_free(&before_text);
	zc_buf_free(&after_text);
	om_outline_report_init(&report);
	CHECK_U64(report.regions.count, 0);
	om_outline_report_free(&report);

	/*
	 * Case K1.  Expected by hand: a description whose exit block does not
	 * exist is a broken region (internal error).  A region inside another
	 * one is outlined (the N cases).
	 */
	CHECK(child_aborts(ABORT_BROKEN_REGION, "a function with a broken OpenMP region reached outlining"));

	/*
	 * Case L1.  Expected by hand: the name main.region0 is taken by an
	 * object, so the child is main.region1 and the object is as it was;
	 * the values are those of case B.
	 */
	join_lines(text, sizeof(text), l1_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		number = ir_symbol_find(&f.module, "main.region0");
		CHECK(number != IR_NONE);
		if (number != IR_NONE) {
			symbol = ir_symbol_at(&f.module, number);
			CHECK_I64(symbol->kind, IR_SYM_OBJECT);
			CHECK_U64(symbol->size, 4);
			CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
		}

		CHECK(func_named(&f, "main.region1") != NULL);
		expect_func(&f, "main", l1_parent_lines);
	}

	fixture_close(&f);
	run_three(l1_input, &b_before, &b_before, &b_team4);

	/*
	 * Case M1.  Expected by hand: with 4-byte pointers the address of s0
	 * is 4 bytes: the fields are v1 (i8, 0), the address of s0 (4), v3
	 * (i32, 8), v2 (i64, 16) and v4 (f64, 24); the context is 32 bytes
	 * aligned to 8; the child's parameters are both i32 and its entry
	 * reads the fields from those offsets.
	 */
	join_lines(text, sizeof(text), m1_input);
	if (fixture_open(&f, &zc_target_i386, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main", m1_parent_lines);
		child = func_named(&f, "main.region0");
		CHECK(child != NULL);
		if (child != NULL) {
			CHECK_U64(child->params.count, 2);
			if (child->params.count == 2) {
				CHECK_I64(((const struct ir_param *)zc_vec_at(&child->params, 0))->type, IR_I32);
				CHECK_I64(((const struct ir_param *)zc_vec_at(&child->params, 1))->type, IR_I32);
			}

			zc_buf_init(&child_text);
			ir_print_func(&f.module, child, &child_text);
			zc_buf_putc(&child_text, '\0');
			for (i = 0;
			     m1_loads[i] != NULL;
			     i++)
				CHECK(strstr((const char *)child_text.data, m1_loads[i]) != NULL);

			CHECK(strstr((const char *)child_text.data, "func $main.region0 local (i32 v1, i32 v2) -> void {\n") != NULL);
			zc_buf_free(&child_text);
		}
	}

	fixture_close(&f);

	/*
	 * Case C3.  Expected by hand: the outer slot s0 and the registers v1
	 * and v2 are each one field though used again, in the order of first
	 * use (s0 at offset 0, v1 at 8, v2 at 12; 16 bytes aligned to 8); the
	 * own slot whose address is stored keeps its address_taken.  The region
	 * stores 3 + 4 = 7 in x, reads it and adds 3: every thread writes 10.
	 */
	join_lines(text, sizeof(text), c3_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			expect_func(&f, "main.region0", c3_child_lines);
			CHECK_U64(report.regions.count, 1);
			if (report.regions.count == 1) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_U64(entry->fields.count, 3);
			}

			expect_field(&report, 0, 0, "x", 0, 1, 0);
			expect_field(&report, 0, 1, NULL, 1, 0, IR_NONE);
			expect_field(&report, 0, 2, NULL, 2, 0, IR_NONE);
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	run_three(c3_input, &c3_run, &c3_run, &c3_run);

	/*
	 * Case S1.  Expected by hand: the switch's cases and default move
	 * with the blocks (the region starts at block 2, so the numbers drop
	 * by one and the exit is block 5 of the child); an even thread writes
	 * 10 and an odd thread 20, so one thread gives 10 and four threads
	 * give 10 + 20 + 10 + 20 = 60.
	 */
	join_lines(text, sizeof(text), s1_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main", s1_parent_lines);
		expect_func(&f, "main.region0", s1_child_lines);
	}

	fixture_close(&f);
	run_three(s1_input, &s1_one, &s1_one, &s1_team4);

	/*
	 * Case N1.  Expected by hand: three regions, each inside the one before.
	 * Thread t of the outermost region (4 threads, or 1) records 16 t + the
	 * team size (4 in a team of 4, 1 in a team of 1: 4, 20, 36, 52), the
	 * regions inside have a team of 1 whatever the team of the outer one
	 * (max-active-levels is 1: [OMP52] 10.1.1) and record 100 + 0, then
	 * 200 + 5 (the value of "a") + 0, then 30 (vm).  So a team of 1 gives
	 * 1 100 205 30, and a team of 4 gives each of 4 20 36 52 followed by 100
	 * 205 30.  The children are made in the order of the walk: the child of
	 * the outermost region first, and the regions inside are found in the
	 * children (so the names are numbered 0, 1, 2 down the nest).  The
	 * outermost region's only field is the address of "a"; the middle one
	 * takes the register that holds that address and vm (both values, in
	 * the order of first use inside it); the innermost takes the same two.
	 * The report names the registers of the function that held them.
	 */
	join_lines(text, sizeof(text), n1_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			expect_func(&f, "main", n1_parent_lines);
			expect_func(&f, "main.region0", n1_region0_lines);
			expect_func(&f, "main.region0.region1", n1_region1_lines);
			expect_func(&f, "main.region0.region1.region2", n1_region2_lines);
			expect_regions_empty(&f, "main");
			expect_regions_empty(&f, "main.region0");
			expect_regions_empty(&f, "main.region0.region1");
			expect_regions_empty(&f, "main.region0.region1.region2");
			number = ir_symbol_find(&f.module, "main.region0");
			inner = ir_symbol_find(&f.module, "main.region0.region1");
			CHECK(number != IR_NONE && inner != IR_NONE && number < inner);
			CHECK(ir_symbol_find(&f.module, "main.region0.region1.region2") != IR_NONE);
			CHECK(inner < ir_symbol_find(&f.module, "main.region0.region1.region2"));
			CHECK_U64(report.regions.count, 3);
			if (report.regions.count == 3) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_STR(entry->child_name, "main.region0");
				CHECK_U64(entry->fields.count, 1);
				entry = zc_vec_at(&report.regions, 1);
				CHECK_STR(entry->child_name, "main.region0.region1");
				CHECK_U64(entry->fields.count, 2);
				entry = zc_vec_at(&report.regions, 2);
				CHECK_STR(entry->child_name, "main.region0.region1.region2");
				CHECK_U64(entry->fields.count, 2);
			}

			expect_field(&report, 0, 0, "a", 0, 1, 0);
			expect_field(&report, 1, 0, NULL, 3, 0, IR_NONE);
			expect_field(&report, 1, 1, NULL, 8, 0, IR_NONE);
			expect_field(&report, 2, 0, NULL, 9, 0, IR_NONE);
			expect_field(&report, 2, 1, NULL, 10, 0, IR_NONE);
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	n1_log_one.bytes = n1_one_bytes;
	n1_log_one.length = sizeof(n1_one_bytes);
	n1_log_four.bytes = n1_team4_bytes;
	n1_log_four.length = sizeof(n1_team4_bytes);
	run_three_log(n1_input, &n1_log_one, &n1_log_one, &n1_log_four);

	/*
	 * Case N2.  Expected by hand: three sibling regions are three children
	 * named in the order of the blocks.  Thread t of region k records
	 * 10 + k + 16 t, so a team of 1 gives 10 11 12 and a team of 4 gives
	 * 10 26 42 58, 11 27 43 59, 12 28 44 60.  Of the 10 blocks of the
	 * function 3 die (the body of each region), so 7 are left.
	 */
	join_lines(text, sizeof(text), n2_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		number = ir_symbol_find(&f.module, "main.region0");
		inner = ir_symbol_find(&f.module, "main.region1");
		CHECK(number != IR_NONE && inner != IR_NONE && number < inner);
		CHECK(ir_symbol_find(&f.module, "main.region2") != IR_NONE);
		CHECK(inner < ir_symbol_find(&f.module, "main.region2"));
		child = func_named(&f, "main");
		CHECK(child != NULL);
		if (child != NULL) {
			CHECK_U64(ir_block_count(child), 7);
			CHECK_U64(child->omp_regions.count, 0);
		}
	}

	fixture_close(&f);
	n2_log_one.bytes = n2_one_bytes;
	n2_log_one.length = sizeof(n2_one_bytes);
	n2_log_four.bytes = n2_team4_bytes;
	n2_log_four.length = sizeof(n2_team4_bytes);
	run_three_log(n2_input, &n2_log_one, &n2_log_one, &n2_log_four);

	/*
	 * Case N3.  Expected by hand: the walk goes down the list of symbols,
	 * so the second region of the function is made before the region
	 * inside the first one: main.region0 is the first region, main.region1
	 * its sibling, and the region inside the first (found when the walk
	 * reaches main.region0) is main.region0.region2.  A team of 4 runs the
	 * first region 4 times, each with the region inside as a team of 1
	 * (1 2 1 2 1 2 1 2), then the sibling 4 times (3 3 3 3).
	 */
	join_lines(text, sizeof(text), n3_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		om_outline_report_init(&report);
		if (fixture_outline(&f, &report)) {
			number = ir_symbol_find(&f.module, "main.region0");
			inner = ir_symbol_find(&f.module, "main.region1");
			CHECK(number != IR_NONE && inner != IR_NONE && number < inner);
			CHECK(ir_symbol_find(&f.module, "main.region0.region2") != IR_NONE);
			CHECK(inner < ir_symbol_find(&f.module, "main.region0.region2"));
			CHECK_U64(report.regions.count, 3);
			if (report.regions.count == 3) {
				entry = zc_vec_at(&report.regions, 0);
				CHECK_STR(entry->child_name, "main.region0");
				entry = zc_vec_at(&report.regions, 1);
				CHECK_STR(entry->child_name, "main.region1");
				entry = zc_vec_at(&report.regions, 2);
				CHECK_STR(entry->child_name, "main.region0.region2");
			}

			expect_regions_empty(&f, "main.region0");
		}

		om_outline_report_free(&report);
	}

	fixture_close(&f);
	n3_log_one.bytes = n3_one_bytes;
	n3_log_one.length = sizeof(n3_one_bytes);
	n3_log_four.bytes = n3_team4_bytes;
	n3_log_four.length = sizeof(n3_team4_bytes);
	run_three_log(n3_input, &n3_log_one, &n3_log_one, &n3_log_four);

	/*
	 * Case N4.  Expected by hand: the same program outlined twice gives
	 * the same module text, byte for byte (the names, the order of the
	 * symbols, the numbers).
	 */
	for (i = 0;
	     i < 2;
	     i++) {
		zc_buf_init(&before_text);
		zc_buf_init(&after_text);
		if (outline_text(i == 0 ? n1_input : n3_input, &before_text) && outline_text(i == 0 ? n1_input : n3_input, &after_text)) {
			CHECK(before_text.length > 0);
			CHECK_U64(before_text.length, after_text.length);
			if (before_text.length == after_text.length && before_text.length > 0)
				CHECK_MEM(before_text.data, after_text.data, before_text.length);
		}

		zc_buf_free(&before_text);
		zc_buf_free(&after_text);
	}

	/*
	 * Case N5.  Expected by hand: the region is blocks 1 to 3 (exit 4) and
	 * has the slots s1 and s2 of its own; the slot s3 is made after it and
	 * the outlining makes the context as a fifth slot.  Blocks 2 and 3 die,
	 * slots s1 and s2 move to the child: the blocks 4 to 8 become 2 to 6 (the
	 * switch's cases 0 and 1 and its default 5, 6 and 7 become 3, 4 and 5),
	 * s3 becomes s1 and the context s2.  The region writes 7 + t + 3 = 10 +
	 * t; the switch value 0, 1 and 2 (the default) then leave 20, 30 and 40
	 * in s3, which the code after the region records.
	 */
	join_lines(text, sizeof(text), n5_input_0);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main", n5_parent_lines);
		child = func_named(&f, "main");
		CHECK(child != NULL);
		if (child != NULL) {
			CHECK_U64(ir_block_count(child), 7);
			CHECK_U64(child->slots.count, 3);
		}
	}

	fixture_close(&f);
	n5_log_one.bytes = n5_a_one_bytes;
	n5_log_one.length = sizeof(n5_a_one_bytes);
	n5_log_four.bytes = n5_a_team4_bytes;
	n5_log_four.length = sizeof(n5_a_team4_bytes);
	run_three_log(n5_input_0, &n5_log_one, &n5_log_one, &n5_log_four);
	n5_log_one.bytes = n5_b_one_bytes;
	n5_log_one.length = sizeof(n5_b_one_bytes);
	n5_log_four.bytes = n5_b_team4_bytes;
	n5_log_four.length = sizeof(n5_b_team4_bytes);
	run_three_log(n5_input_1, &n5_log_one, &n5_log_one, &n5_log_four);
	n5_log_one.bytes = n5_c_one_bytes;
	n5_log_one.length = sizeof(n5_c_one_bytes);
	n5_log_four.bytes = n5_c_team4_bytes;
	n5_log_four.length = sizeof(n5_c_team4_bytes);
	run_three_log(n5_input_2, &n5_log_one, &n5_log_one, &n5_log_four);

	/*
	 * Case N6.  Expected by hand: a child is made with the section and the
	 * discardable mark of the function it came from (the same interned
	 * name), is local, and does not keep what the parent keeps.  The first
	 * function's child is region0 (the number is one for the module) and the
	 * second's is region1.
	 */
	join_lines(text, sizeof(text), n6_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "g.region0", n6_g_child_lines);
		expect_func(&f, "kept.region1", n6_k_child_lines);
		number = ir_symbol_find(&f.module, "g.region0");
		inner = ir_symbol_find(&f.module, "g");
		CHECK(number != IR_NONE && inner != IR_NONE);
		if (number != IR_NONE && inner != IR_NONE) {
			symbol = ir_symbol_at(&f.module, number);
			CHECK_I64(symbol->discardable, 1);
			CHECK_I64(symbol->keep, 0);
			CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
			CHECK(symbol->section == ir_symbol_at(&f.module, inner)->section);
		}

		number = ir_symbol_find(&f.module, "kept.region1");
		inner = ir_symbol_find(&f.module, "kept");
		CHECK(number != IR_NONE && inner != IR_NONE);
		if (number != IR_NONE && inner != IR_NONE) {
			symbol = ir_symbol_at(&f.module, number);
			CHECK_I64(symbol->discardable, 0);
			CHECK_I64(symbol->keep, 0);
			CHECK(symbol->section == NULL);
			CHECK_I64(ir_symbol_at(&f.module, inner)->keep, 1);
		}
	}

	fixture_close(&f);
	n6_log_one.bytes = n6_one_bytes;
	n6_log_one.length = sizeof(n6_one_bytes);
	n6_log_four.bytes = n6_team4_bytes;
	n6_log_four.length = sizeof(n6_team4_bytes);
	run_three_log(n6_input, &n6_log_one, &n6_log_one, &n6_log_four);

	/*
	 * Case N7.  Expected by hand: the number of threads of the region inside
	 * is a register made outside the outer region, so it is a field of the
	 * outer region (a value, the only one) though no instruction of the
	 * outer region names it; the child loads it, and the fork that makes the
	 * inner child gets that register.  The region inside runs as a team of 1
	 * whatever it asks for (max-active-levels is 1: [OMP52] 10.1.1), so it
	 * records the team size 1 once per thread of the outer team.
	 */
	join_lines(text, sizeof(text), n7_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main", n7_parent_lines);
		expect_func(&f, "main.region0", n7_region0_lines);
		expect_func(&f, "main.region0.region1", n7_region1_lines);
	}

	fixture_close(&f);
	n7_log_one.bytes = n7_one_bytes;
	n7_log_one.length = sizeof(n7_one_bytes);
	n7_log_four.bytes = n7_team4_bytes;
	n7_log_four.length = sizeof(n7_team4_bytes);
	run_three_log(n7_input, &n7_log_one, &n7_log_one, &n7_log_four);

	/*
	 * Case N7b.  Expected by hand: the outer region's own code uses the
	 * register v3 (9), and the region inside asks for 2 threads (v1) with
	 * an if value (v2, 1) and proc_bind close (3, 768).  The outer region's
	 * fields are in the order of use: the instructions first (v3), then the
	 * clauses of the region inside in the order number of threads, if value
	 * (v1, v2), each 4 bytes (12 bytes in all).  The fork of the inner child
	 * gets the loaded number of threads and the flags: the comparison of the
	 * if value with 0 ored with 768.  The outer thread records 9 + 1, the
	 * region inside (a team of 1) records 7.
	 */
	join_lines(text, sizeof(text), n7b_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		expect_func(&f, "main", n7b_parent_lines);
		expect_func(&f, "main.region0", n7b_region0_lines);
	}

	fixture_close(&f);
	n7b_log_one.bytes = n7b_one_bytes;
	n7b_log_one.length = sizeof(n7b_one_bytes);
	n7b_log_four.bytes = n7b_team4_bytes;
	n7b_log_four.length = sizeof(n7b_team4_bytes);
	run_three_log(n7b_input, &n7b_log_one, &n7b_log_one, &n7b_log_four);

	/*
	 * Case N11.  Expected by hand: the region's own slot moves to the child
	 * though no block dies and nothing is in the context, so the function
	 * has no slot left and the same three blocks.  Every thread records 5.
	 */
	join_lines(text, sizeof(text), n11_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL))
		expect_func(&f, "main", n11_parent_lines);

	fixture_close(&f);
	n11_log_one.bytes = n11_one_bytes;
	n11_log_one.length = sizeof(n11_one_bytes);
	n11_log_four.bytes = n11_team4_bytes;
	n11_log_four.length = sizeof(n11_team4_bytes);
	run_three_log(n11_input, &n11_log_one, &n11_log_one, &n11_log_four);

	/*
	 * Case N8.  Expected by hand: a thread number is the argument only in
	 * the code the region itself runs: the first block of the outer region,
	 * the block that follows the region inside (it is the outer region's
	 * code), and the code inside the region inside (which is that region's
	 * own).  No call of the runtime's thread number is left in any function;
	 * the outer child has 2 copies of its argument, the inner child 1.  Thread
	 * t records t, then 100 + 0 (the inner team is 1), then 50 + t.
	 */
	join_lines(text, sizeof(text), n8_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		zc_buf_init(&before_text);
		print_module(&f, &before_text);
		CHECK_U64(count_text((const char *)before_text.data, "call.i32 $__zomp_thread_num"), 0);
		zc_buf_free(&before_text);
		zc_buf_init(&after_text);
		child = func_named(&f, "main.region0");
		CHECK(child != NULL);
		if (child != NULL) {
			ir_print_func(&f.module, child, &after_text);
			zc_buf_putc(&after_text, '\0');
			CHECK_U64(count_text((const char *)after_text.data, "copy.i32 v2"), 2);
		}

		zc_buf_free(&after_text);
		zc_buf_init(&after_text);
		child = func_named(&f, "main.region0.region1");
		CHECK(child != NULL);
		if (child != NULL) {
			ir_print_func(&f.module, child, &after_text);
			zc_buf_putc(&after_text, '\0');
			CHECK_U64(count_text((const char *)after_text.data, "copy.i32 v2"), 1);
		}

		zc_buf_free(&after_text);
	}

	fixture_close(&f);
	n8_log_one.bytes = n8_one_bytes;
	n8_log_one.length = sizeof(n8_one_bytes);
	n8_log_four.bytes = n8_team4_bytes;
	n8_log_four.length = sizeof(n8_team4_bytes);
	run_three_log(n8_input, &n8_log_one, &n8_log_one, &n8_log_four);

	/*
	 * Case N9.  Expected by hand, for the middle child of N1 (the middle
	 * region moved into main.region0 with its blocks 2 to 6 and exit 7, its
	 * registers 9 to 14 and no slot; the innermost region inside it has
	 * blocks 4 to 5 (exit 6), no slot and registers 11 to 14; the middle
	 * region has the 2 fields).  The blocks: its entry 1 + 5 blocks of the
	 * region + the exit 1 = 7, minus the 1 block of the innermost region's
	 * body that died = 6.  The slots: 0 of its own - 0 that moved + the 1 of
	 * the innermost region's context = 1.  The registers: 2 arguments + 6 of
	 * its own + 2 fields + 2 (the context's address and the child's address
	 * that the call of the innermost region needs; its fields are values, so
	 * no address of an outer slot and no clause) = 12.
	 */
	join_lines(text, sizeof(text), n1_input);
	if (fixture_open(&f, &zc_target_x86_64, text) && fixture_outline(&f, NULL)) {
		child = func_named(&f, "main.region0.region1");
		CHECK(child != NULL);
		if (child != NULL) {
			CHECK_U64(ir_block_count(child), 6);
			CHECK_U64(child->slots.count, 1);
			CHECK_U64(child->vreg_count, 12);
		}
	}

	fixture_close(&f);

	/*
	 * Case N10.  Expected by hand: a parallel region that holds a copy is
	 * a broken description (the verifier says so before the outlining
	 * looks at the copies), so the pass stops with the message of a broken
	 * region.
	 */
	CHECK(child_aborts(ABORT_COPIES, "a function with a broken OpenMP region reached outlining"));

	/* Prints the summary line the test runner reads. */
	/* The scopes of the parent and of the child are gone, and every slot and call is in the root. */
	join_lines(text, sizeof(text), scoped_input);
	if (fixture_open(&f, &zc_target_x86_64, text)) {
		if (fixture_outline(&f, NULL)) {
			print_module(&f, &after_text);
			CHECK(strstr((const char *)after_text.data, "scope") == NULL);
			CHECK_U64(count_text((const char *)after_text.data, "call.void $use()"), 2);
			zc_buf_free(&after_text);
			number = ir_symbol_find(&f.module, "main.region0");
			CHECK(number != IR_NONE);
			if (number != IR_NONE)
				CHECK_U64(ir_symbol_at(&f.module, number)->func->scopes.count, 1);

			number = ir_symbol_find(&f.module, "main");
			CHECK_U64(ir_symbol_at(&f.module, number)->func->scopes.count, 1);
		}
	}

	fixture_close(&f);

	status = check_report("test_om_outline");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
