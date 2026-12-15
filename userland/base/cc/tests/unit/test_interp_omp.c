/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the interpreter's OpenMP mode: __zomp_fork runs the region
 * body once per thread of the team, one thread after another; every
 * worksharing goes to thread 0 and barriers do nothing.
 *
 * The inputs are IR text written by hand (and a C file run through the
 * ccrun tool).  Each program records numbers in a global array and prints
 * them with putchar at the end, so the expected output is the list of
 * numbers the specification says the threads see.
 *
 * Cases written:
 * 1. A fork with omp_team 4: the body runs for threads 0, 1, 2 and 3 in
 *    order, each seeing its number and the team size 4.
 * 2. omp_team 0 and 1, and a fork with the serial flag: a team of 1.
 * 3. A fork inside a region body (nested): a team of 1.
 * 4. The thread number and team size are inherited by functions the body
 *    calls.
 * 5. A fork inside a loop, and a context pointer shared by the threads.
 * 6. A body that is not a function of the module, has the wrong type, or a
 *    call with the wrong number of arguments: a trap.
 * 7. The number of threads requested, and the limit.
 * 8. The ccrun tool: -fopenmp and --omp-team.
 * 9. A module that still has an unoutlined region: an internal error.
 * 10. A body that never ends stops at the step limit.
 * 11. A program that defines __zomp_fork itself calls its own function.
 *
 * Not written yet: __zomp_ws_loop, __zomp_ws_next, __zomp_ws_single,
 * __zomp_ws_end, the barrier, reduce, atomic, critical and ordered entries,
 * the omp_* inquiry functions and omp_get_wtime.
 */

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* The room for the text of one generated program. */
#define TEXT_SIZE 8192

/* The longest path or command the tool tests build. */
#define PATH_SIZE 2048

/*
 * The declarations every program starts with: the functions it may call and
 * the global array the threads record in (log, 32 numbers) with the count of
 * the numbers recorded so far (k).
 */
#define DECLS \
	"declare func $__zomp_thread_num\n" \
	"declare func $__zomp_team_size\n" \
	"declare func $putchar\n" \
	"object $log size 128 align 4 local zero\n" \
	"object $k size 4 align 4 local zero\n"

/* The declaration of the fork entry, for a program that does not define one. */
#define FORK_DECL "declare func $__zomp_fork\n"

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
#define DUMP_HEAD \
	"func $dump local () -> i32 {\n" \
	"b0:\n" \
	"  v1 = load.i32 [$k+0] align 4\n" \
	"  v2 = const.i32 0\n" \
	"  br b1\n" \
	"b1:\n" \
	"  v3 = icmp.slt.i32 v2, v1\n" \
	"  cbr v3, b2, b3\n"
#define DUMP_TAIL \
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

/* A body that records its own thread number (the second argument). */
#define BODY_NUMBER \
	"func $body local (i64 v1, i32 v2) -> void {\n" \
	"b0:\n" \
	"  call.void $rec(i32 v2)\n" \
	"  ret\n" \
	"}\n"

/*
 * A body that records thread * 16 + team size, or 99 when the number it asks
 * the runtime for is not the number it was started with.
 */
#define BODY_SEES_HEAD \
	"func $body local (i64 v1, i32 v2) -> void {\n" \
	"b0:\n" \
	"  v4 = call.i32 $__zomp_thread_num()\n" \
	"  v5 = icmp.ne.i32 v4, v2\n" \
	"  cbr v5, b1, b2\n" \
	"b1:\n" \
	"  v6 = const.i32 99\n" \
	"  br b3\n"
#define BODY_SEES_TAIL \
	"b2:\n" \
	"  v7 = mul.i32 v2, 16\n" \
	"  v8 = call.i32 $__zomp_team_size()\n" \
	"  v6 = add.i32 v7, v8\n" \
	"  br b3\n" \
	"b3:\n" \
	"  call.void $rec(i32 v6)\n" \
	"  ret\n" \
	"}\n"

/*
 * Joins the pieces (a list of strings ending with NULL) into text, which must
 * have room for them.
 */
static void
join(
	char *text,
	size_t size,
	...)
{
	va_list pieces;
	const char *piece;
	size_t used;
	size_t length;

	/* Appends each piece in turn. */
	text[0] = '\0';
	used = 0;
	va_start(pieces, size);
	piece = va_arg(pieces, const char *);
	while (piece != NULL) {
		length = strlen(piece);
		CHECK(used + length + 1 <= size);
		if (used + length + 1 > size)
			break;

		memcpy(text + used, piece, length + 1);
		used += length;
		piece = va_arg(pieces, const char *);
	}

	va_end(pieces);
}

/*
 * Makes the text of a program that forks $body once with the requested
 * number of threads and the flags, then prints the log.  The head holds the
 * declarations and functions before main.
 */
static void
make_text(
	char *text,
	size_t size,
	const char *head,
	int requested,
	unsigned flags)
{
	char main_text[512];
	int length;

	/* A main that forks once and returns the count. */
	length = snprintf(main_text, sizeof(main_text),
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 %d, i32 %u)\n"
		"  v2 = call.i32 $dump()\n"
		"  ret v2\n"
		"}\n",
		requested, flags);
	CHECK(length > 0 && (size_t)length < sizeof(main_text));
	join(text, size, head, main_text, (const char *)NULL);
}

/*
 * Reads, verifies and runs a program on x86_64; returns 1 when it started.
 *
 * A program that does not read or verify is a failed check, and its
 * diagnostics and text are shown.
 */
static int
run_program(
	const struct ir_interp_options *options,
	const char *text,
	struct ir_interp_result *result)
{
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	char *log_text;
	size_t log_size;
	int parsed;
	int verified;
	int ran;

	/* Starts with an empty result, which is safe to free whatever happens next. */
	memset(result, 0, sizeof(*result));
	zc_buf_init(&result->output);
	result->status = IR_INTERP_TRAP;

	/* The diagnostics go to memory. */
	log_text = NULL;
	log_size = 0;
	log = open_memstream(&log_text, &log_size);
	CHECK(log != NULL);
	if (log == NULL)
		return 0;

	zc_diag_init(&diag, "test_interp_omp", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);

	/* Reads the program and checks it against the IR rules. */
	parsed = ir_parse(text, strlen(text), "test.ir", &module);
	CHECK_I64(parsed, 0);
	verified = -1;
	if (parsed == 0) {
		verified = ir_verify(&module, &diag);
		CHECK_I64(verified, 0);
	}

	if (parsed != 0 || verified != 0) {
		fflush(log);
		printf("  diagnostics: %s\n  program:\n%s\n", log_text, text);
		ir_module_free(&module);
		fclose(log);
		free(log_text);
		return 0;
	}

	/* Runs it. */
	ran = ir_interp_run(&module, options, result);
	CHECK_I64(ran, 0);
	ir_module_free(&module);
	fclose(log);
	free(log_text);

	/* Reports whether the run started. */
	if (ran != 0)
		return 0;

	return 1;
}

/*
 * Runs a complete program with an omp_team and a step limit and checks that
 * it exits with the count and printed exactly the expected numbers.
 */
static void
expect_output(
	const char *label,
	unsigned omp_team,
	uint64_t step_limit,
	const char *text,
	const unsigned char *expected,
	size_t count)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned long before;
	int started;

	before = check_failures;
	ir_interp_options_init(&options);
	options.omp_team = omp_team;
	if (step_limit != 0)
		options.step_limit = step_limit;

	started = run_program(&options, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, (int)count);
	CHECK_U64(result.output.length, count);
	if (result.output.length == count && count > 0)
		CHECK_MEM(result.output.data, expected, count);

	if (check_failures != before)
		printf("  case: %s\n  status: %d message: %s\n", label, (int)result.status, result.message);

	ir_interp_result_free(&result);
}

/*
 * Runs a forking program (the head and a main that forks $body) with an
 * omp_team and checks the printed numbers.
 */
static void
expect_log(
	const char *label,
	unsigned omp_team,
	const char *head,
	int requested,
	unsigned flags,
	const unsigned char *expected,
	size_t count)
{
	char text[TEXT_SIZE];

	make_text(text, sizeof(text), head, requested, flags);
	expect_output(label, omp_team, 0, text, expected, count);
}

/*
 * Runs a program given as complete text and checks that it ends in the
 * status, and for a trap that the message holds the part.
 */
static void
expect_end(
	const char *label,
	unsigned omp_team,
	uint64_t step_limit,
	const char *text,
	enum ir_interp_status status,
	const char *message_part)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned long before;
	int started;

	before = check_failures;
	ir_interp_options_init(&options);
	options.omp_team = omp_team;
	if (step_limit != 0)
		options.step_limit = step_limit;

	started = run_program(&options, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, status);
	if (message_part != NULL)
		CHECK(strstr(result.message, message_part) != NULL);

	if (check_failures != before)
		printf("  case: %s\n  status: %d message: %s\n", label, (int)result.status, result.message);

	ir_interp_result_free(&result);
}

/*
 * Checks the fork of a team: every thread runs in order and sees its number
 * and the size of the team.
 */
static void
test_team(void)
{
	static const unsigned char four[] = { 4, 20, 36, 52 };
	static const unsigned char one[] = { 1 };
	char head[TEXT_SIZE];

	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL, BODY_SEES_HEAD, BODY_SEES_TAIL, (const char *)NULL);

	/*
	 * Expected from [OMP52] 10.1 (printed page 223) and 10.1.1 (printed
	 * page 226): a team of 4 threads runs the structured block once in
	 * each thread, the threads are numbered 0 to 3, so the body sees
	 * thread * 16 + 4 = 4, 20, 36, 52; the code after the region runs
	 * once, so the log is printed once.
	 */
	expect_log("team of 4", 4, head, 0, 0, four, 4);

	/*
	 * Expected from [OMP52] 10.1.1 (printed page 226): where the limit
	 * allows only one thread (0 or 1 here) the team has the one thread,
	 * number 0, so the body sees 0 * 16 + 1 = 1.
	 */
	expect_log("omp_team 0", 0, head, 0, 0, one, 1);
	expect_log("omp_team 1", 1, head, 0, 0, one, 1);

	/*
	 * Expected from [OMP52] 10.1.1 (printed page 226): a region that is
	 * serialized (the flag asks for one thread) has a team of 1 whatever
	 * the limit.
	 */
	expect_log("serial flag", 4, head, 0, 1, one, 1);
}

/*
 * Checks a fork in a fork, and the inheritance of the numbers by calls.
 */
static void
test_nested(void)
{
	static const unsigned char nested[] = { 1, 17, 33, 49 };
	static const unsigned char inside_one[] = { 4, 8, 12, 16 };
	static const unsigned char called[] = { 4, 20, 36, 52 };
	char head[TEXT_SIZE];

	/*
	 * Expected from [OMP52] 10.1.1 (printed page 226): max-active-levels-var
	 * is 1, so the region inside an active region has a team of 1.  Each
	 * of the 4 outer threads t runs the inner body once, as thread 0 of 1,
	 * and records t * 16 + 0 * 4 + 1 = 1, 17, 33, 49.
	 */
	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL,
		"func $inner local (i64 v1, i32 v2) -> void {\n"
		"b0:\n"
		"  v3 = trunc.i32.i64 v1\n"
		"  v4 = mul.i32 v3, 16\n"
		"  v5 = mul.i32 v2, 4\n"
		"  v6 = add.i32 v4, v5\n"
		"  v7 = call.i32 $__zomp_team_size()\n"
		"  v8 = add.i32 v6, v7\n"
		"  call.void $rec(i32 v8)\n"
		"  ret\n"
		"}\n",
		"func $body local (i64 v1, i32 v2) -> void {\n"
		"b0:\n"
		"  v3 = globaladdr $inner\n"
		"  v4 = zext.i64.i32 v2\n"
		"  call.void $__zomp_fork(i64 v3, i64 v4, i32 0, i32 0)\n"
		"  ret\n"
		"}\n",
		(const char *)NULL);
	expect_log("nested fork", 4, head, 0, 0, nested, 4);

	/*
	 * Expected from [OMP52] 10.1.1 (printed page 226): a region whose
	 * outer team has one thread is not active, so no active level is used
	 * up and the inner region may have 4 threads: with the outer thread 0,
	 * the inner thread t records 0 * 16 + t * 4 + 4 = 4, 8, 12, 16.
	 */
	expect_log("nested in a team of 1", 4, head, 1, 0, inside_one, 4);

	/*
	 * Expected from [OMP52] 18.2.2 and 18.2.4 (printed pages 349, 350): a
	 * function called from the region body is in the same team, so it
	 * sees the thread's number and the team size 4: thread * 16 + 4.
	 */
	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL,
		"func $help local () -> void {\n"
		"b0:\n"
		"  v1 = call.i32 $__zomp_thread_num()\n"
		"  v2 = mul.i32 v1, 16\n"
		"  v3 = call.i32 $__zomp_team_size()\n"
		"  v4 = add.i32 v2, v3\n"
		"  call.void $rec(i32 v4)\n"
		"  ret\n"
		"}\n",
		"func $body local (i64 v1, i32 v2) -> void {\n"
		"b0:\n"
		"  call.void $help()\n"
		"  ret\n"
		"}\n",
		(const char *)NULL);
	expect_log("helper inherits", 4, head, 0, 0, called, 4);
}

/*
 * Checks a fork in a loop and a context pointer.
 */
static void
test_loop_and_context(void)
{
	static const unsigned char twice[] = { 0, 1, 2, 3, 0, 1, 2, 3 };
	static const unsigned char shared[] = { 1, 2, 3, 4 };
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	/*
	 * Expected from [OMP52] 10.1 (printed page 223): each time the loop
	 * meets the region it makes a team again, so the numbers 0 to 3
	 * appear in order, twice.
	 */
	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL, BODY_NUMBER, (const char *)NULL);
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = const.i32 0\n"
		"  br b1\n"
		"b1:\n"
		"  v2 = icmp.slt.i32 v1, 2\n"
		"  cbr v2, b2, b3\n"
		"b2:\n"
		"  v3 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v3, i64 0, i32 0, i32 0)\n"
		"  v1 = add.i32 v1, 1\n"
		"  br b1\n"
		"b3:\n"
		"  v4 = call.i32 $dump()\n"
		"  ret v4\n"
		"}\n",
		(const char *)NULL);
	expect_output("fork in a loop", 4, 0, text, twice, 8);

	/*
	 * Expected from [OMP52] 10.1 (printed page 223): the threads share
	 * the variables of the enclosing function; thread t stores t + 1 in
	 * element t of the array the context points to, so after the region
	 * the array holds 1, 2, 3, 4.
	 */
	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL,
		"func $body local (i64 v1, i32 v2) -> void {\n"
		"b0:\n"
		"  v3 = zext.i64.i32 v2\n"
		"  v4 = shl.i64 v3, 2\n"
		"  v5 = add.i64 v1, v4\n"
		"  v6 = add.i32 v2, 1\n"
		"  store.i32 [v5+0], v6 align 4\n"
		"  ret\n"
		"}\n",
		(const char *)NULL);
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n"
		"  slot s0 size 16 align 8 taken\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v2, i64 v1, i32 0, i32 0)\n"
		"  v3 = load.i32 [v1+0] align 4\n"
		"  call.void $rec(i32 v3)\n"
		"  v4 = load.i32 [v1+4] align 4\n"
		"  call.void $rec(i32 v4)\n"
		"  v5 = load.i32 [v1+8] align 4\n"
		"  call.void $rec(i32 v5)\n"
		"  v6 = load.i32 [v1+12] align 4\n"
		"  call.void $rec(i32 v6)\n"
		"  v7 = call.i32 $dump()\n"
		"  ret v7\n"
		"}\n",
		(const char *)NULL);
	expect_output("shared context", 4, 0, text, shared, 4);
}

/*
 * Checks the traps of a fork with a body that cannot be called.
 */
static void
test_traps(void)
{
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL, (const char *)NULL);

	/* The body is the address of an object. */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $log\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("body is data", 4, 0, text, IR_INTERP_TRAP, "call through non-function pointer");

	/* The body takes one argument. */
	join(text, sizeof(text), head,
		"func $body local (i64 v1) -> void {\n"
		"b0:\n"
		"  ret\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("body takes one argument", 4, 0, text, IR_INTERP_TRAP, "__zomp_fork body has the wrong type");

	/* The body returns a value. */
	join(text, sizeof(text), head,
		"func $body local (i64 v1, i32 v2) -> i32 {\n"
		"b0:\n"
		"  ret 0\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("body returns a value", 4, 0, text, IR_INTERP_TRAP, "__zomp_fork body has the wrong type");

	/* The call has three arguments. */
	join(text, sizeof(text), head, BODY_NUMBER,
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("three arguments", 4, 0, text, IR_INTERP_TRAP, "wrong arguments");

	/* The body's arguments are not (pointer, int): two ints, two pointers. */
	join(text, sizeof(text), head,
		"func $body local (i32 v1, i32 v2) -> void {\n"
		"b0:\n"
		"  ret\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("body takes two ints", 4, 0, text, IR_INTERP_TRAP, "__zomp_fork body has the wrong type");
	join(text, sizeof(text), head,
		"func $body local (i64 v1, i64 v2) -> void {\n"
		"b0:\n"
		"  ret\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("body takes two pointers", 4, 0, text, IR_INTERP_TRAP, "__zomp_fork body has the wrong type");

	/* The call has five arguments. */
	join(text, sizeof(text), head, BODY_NUMBER,
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("five arguments", 4, 0, text, IR_INTERP_TRAP, "wrong arguments");

	/* The body is an address inside a function, not the function's own address. */
	join(text, sizeof(text), head, BODY_NUMBER,
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body+8\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("body in the middle of a function", 4, 0, text, IR_INTERP_TRAP, "call through non-function pointer");

	/* The body is a function that has no body of its own. */
	join(text, sizeof(text), head,
		"declare func $g\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $g\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("function without a body", 4, 0, text, IR_INTERP_TRAP, "__zomp_fork body has the wrong type");
}

/*
 * Checks the size of the team against the number requested.
 */
static void
test_requested(void)
{
	static const unsigned char two[] = { 0, 1 };
	static const unsigned char four[] = { 0, 1, 2, 3 };
	static const unsigned char one[] = { 0 };
	char head[TEXT_SIZE];

	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL, BODY_NUMBER, (const char *)NULL);

	/*
	 * Expected from [OMP52] 10.1.1 (printed page 226) and 10.1.2 (printed
	 * page 227): the num_threads value is used when it is positive, but
	 * not beyond thread-limit-var (4 here); without a positive value the
	 * team has nthreads-var threads (4 here).  A limit of 1 allows only
	 * one thread.
	 */
	expect_log("request 2", 4, head, 2, 0, two, 2);
	expect_log("request 8", 4, head, 8, 0, four, 4);
	expect_log("request 0", 4, head, 0, 0, four, 4);
	expect_log("request -1", 4, head, -1, 0, four, 4);
	expect_log("request 3 with a limit of 1", 1, head, 3, 0, one, 1);

	/* A limit larger than an int still limits a request of 2 to 2 (and does not turn negative). */
	expect_log("request 2 with a huge limit", 0xffffffffU, head, 2, 0, two, 2);
}

/*
 * Checks that a body that never ends stops at the step limit, and that a
 * program's own function named __zomp_fork is called like any function.
 */
static void
test_limit_and_definition(void)
{
	static const unsigned char own[] = { 5 };
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	/* A body that jumps to itself runs out of steps (the run stops with the limit status). */
	join(head, sizeof(head), DECLS, FORK_DECL, REC, DUMP_HEAD, DUMP_TAIL, (const char *)NULL);
	join(text, sizeof(text), head,
		"func $body local (i64 v1, i32 v2) -> void {\n"
		"b0:\n"
		"  br b0\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $body\n"
		"  call.void $__zomp_fork(i64 v1, i64 0, i32 0, i32 0)\n"
		"  ret 0\n"
		"}\n",
		(const char *)NULL);
	expect_end("endless body", 4, 10000, text, IR_INTERP_LIMIT, NULL);

	/* A defined function with the name is an ordinary function: it runs once and the interpreter makes no team. */
	join(text, sizeof(text), DECLS, REC, DUMP_HEAD, DUMP_TAIL,
		"func $__zomp_fork global (i64 v1, i64 v2, i32 v3, i32 v4) -> void {\n"
		"b0:\n"
		"  call.void $rec(i32 5)\n"
		"  ret\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  call.void $__zomp_fork(i64 0, i64 0, i32 0, i32 0)\n"
		"  v1 = call.i32 $dump()\n"
		"  ret v1\n"
		"}\n",
		(const char *)NULL);
	expect_output("defined __zomp_fork", 4, 0, text, own, 1);
}

/*
 * Checks that a module that still has an OpenMP region stops the
 * interpreter with an internal error (the process aborts).
 */
static void
test_unoutlined_region(void)
{
	static const char text[] =
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  ret 0\n"
		"}\n";
	struct zc_diag diag;
	struct ir_module module;
	struct ir_interp_result result;
	struct ir_interp_options options;
	struct ir_omp_region *region;
	const struct ir_symbol *symbol;
	uint32_t number;
	pid_t child;
	pid_t waited;
	int status;
	int parsed;

	/* The child reads a module, gives main a region description and runs it. */
	child = fork();
	CHECK(child >= 0);
	if (child < 0)
		return;

	if (child == 0) {
		check_child_no_core();
		zc_diag_init(&diag, "test_interp_omp", stderr);
		ir_module_init(&module, &zc_target_x86_64, &diag);
		parsed = ir_parse(text, strlen(text), "test.ir", &module);
		if (parsed != 0)
			_exit(3);

		number = ir_symbol_find(&module, "main");
		if (number == IR_NONE)
			_exit(4);

		symbol = ir_symbol_at(&module, number);
		region = zc_vec_push(&symbol->func->omp_regions);
		memset(region, 0, sizeof(*region));
		region->kind = IR_OMP_PARALLEL;
		region->parent = IR_NONE;
		zc_vec_init(&region->copies, sizeof(struct ir_omp_copy));
		ir_interp_options_init(&options);
		ir_interp_run(&module, &options, &result);

		/* Not reached: the run must have aborted. */
		_exit(0);
	}

	/* The parent waits and expects the abort signal. */
	waited = waitpid(child, &status, 0);
	CHECK(waited == child);
	CHECK(WIFSIGNALED(status));
	if (WIFSIGNALED(status))
		CHECK_I64(WTERMSIG(status), SIGABRT);
	else
		printf("  child ended with status %d\n", status);
}

/* The directory made for this run alone. */
static char run_directory[PATH_SIZE];

/* The directory of the host tools. */
static const char *host_bin;

/*
 * Makes the directory the tool tests work in, under TMPDIR; returns 1 when
 * it is ready.  Without TMPDIR (or with an empty one) the check fails and
 * says why, and the directory is not made in /tmp.
 */
static int
work_setup(void)
{
	char work_directory[PATH_SIZE];
	const char *temporary;
	int status;

	/* The tools come from the directory the test runner names. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("  ZCC_HOST_BIN is not set: the ccrun cases cannot run\n");
		CHECK(host_bin != NULL && host_bin[0] != '\0');
		return 0;
	}

	/* A private directory under the temporary directory, made afresh. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0') {
		printf("  TMPDIR is not set: the ccrun cases need a work directory under it\n");
		CHECK(temporary != NULL && temporary[0] != '\0');
		return 0;
	}

	CHECK(strlen(temporary) + 64 < sizeof(work_directory));
	snprintf(work_directory, sizeof(work_directory), "%s/zcc-test-interp-omp-XXXXXX", temporary);
	CHECK(mkdtemp(work_directory) != NULL);
	snprintf(run_directory, sizeof(run_directory), "%s/run-%ld-%ld", work_directory, (long)getpid(), (long)time(NULL));
	status = mkdir(run_directory, 0777);
	CHECK_I64(status, 0);
	return status == 0;
}

/* Runs a command with the shell; returns its exit status, or 128 and more for a signal. */
static int
run_command(
	const char *command)
{
	pid_t child;
	pid_t waited;
	int status;

	/* The child leaves no core file if a tool aborts. */
	child = fork();
	if (child < 0)
		return -1;

	if (child == 0) {
		check_child_no_core();
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);
		_exit(127);
	}

	/* Waits for it. */
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return -1;

	if (WIFEXITED(status))
		return WEXITSTATUS(status);

	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);

	return -1;
}

/*
 * Runs ccrun with the options on the file of the run's directory; returns
 * its exit status and leaves its standard output in out.txt.
 */
static int
run_ccrun(
	const char *options,
	const char *file)
{
	char command[PATH_SIZE];
	int length;

	/* The directory is the run's, so the output stays in it. */
	length = snprintf(command, sizeof(command), "cd '%s' && '%s/ccrun' %s %s > out.txt 2> err.txt", run_directory, host_bin, options, file);
	CHECK(length > 0 && (size_t)length < sizeof(command));
	return run_command(command);
}

/*
 * Returns 1 when the last line of out.txt is the text (without the newline).
 */
static int
last_line_is(
	const char *expected)
{
	char path[PATH_SIZE];
	char line[256];
	char last[256];
	FILE *file;
	char *got;
	size_t length;

	/* Reads the output a line at a time, keeping the last. */
	snprintf(path, sizeof(path), "%s/out.txt", run_directory);
	file = fopen(path, "r");
	CHECK(file != NULL);
	if (file == NULL)
		return 0;

	last[0] = '\0';
	got = fgets(line, sizeof(line), file);
	while (got != NULL) {
		snprintf(last, sizeof(last), "%s", line);
		got = fgets(line, sizeof(line), file);
	}

	fclose(file);
	length = strlen(last);
	if (length > 0 && last[length - 1] == '\n')
		last[length - 1] = '\0';

	if (strcmp(last, expected) != 0) {
		printf("  last line: \"%s\", expected \"%s\"\n", last, expected);
		return 0;
	}

	return 1;
}

/*
 * Checks the ccrun tool: a C file that forks, with and without -fopenmp,
 * and a team size that is not a number in range.
 */
static void
test_ccrun(void)
{
	static const char source[] =
		"void __zomp_fork(void (*)(void *, int), void *, int, unsigned);\n"
		"static int count;\n"
		"static void body(void *context, int thread)\n"
		"{\n"
		"\tcount = count + 1;\n"
		"}\n"
		"int main(void)\n"
		"{\n"
		"\t__zomp_fork(body, 0, 0, 0u);\n"
		"\treturn count;\n"
		"}\n";
	char path[PATH_SIZE];
	int ready;
	int status;
	int error;

	ready = work_setup();
	if (!ready)
		return;

	snprintf(path, sizeof(path), "%s/fork.c", run_directory);
	error = zc_file_write(path, source, strlen(source), 0644);
	CHECK_I64(error, 0);

	/*
	 * Expected from [OMP52] 10.1 (printed page 223): the body runs once
	 * in each of the 3 threads, so the program returns 3, with and
	 * without -fopenmp.
	 */
	status = run_ccrun("--omp-team=3", "fork.c");
	CHECK_I64(status, 0);
	CHECK(last_line_is("ccrun: exit 3"));
	status = run_ccrun("-fopenmp --omp-team=3", "fork.c");
	CHECK_I64(status, 0);
	CHECK(last_line_is("ccrun: exit 3"));

	/* Without the option the team is 1. */
	status = run_ccrun("", "fork.c");
	CHECK_I64(status, 0);
	CHECK(last_line_is("ccrun: exit 1"));

	/* A value that is not a number from 0 to 1024 is a usage error. */
	status = run_ccrun("--omp-team=x", "fork.c");
	CHECK_I64(status, 2);
	status = run_ccrun("--omp-team=1025", "fork.c");
	CHECK_I64(status, 2);
	status = run_ccrun("--omp-team=", "fork.c");
	CHECK_I64(status, 2);

	/* The largest team is accepted. */
	status = run_ccrun("--omp-team=1024", "fork.c");
	CHECK_I64(status, 0);
	CHECK(last_line_is("ccrun: exit 1024"));
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* The forked team and its numbers. */
	test_team();
	test_nested();
	test_loop_and_context();
	test_requested();

	/* The bodies and calls that must stop the run. */
	test_traps();
	test_limit_and_definition();
	test_unoutlined_region();

	/* The tool. */
	test_ccrun();

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_interp_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
