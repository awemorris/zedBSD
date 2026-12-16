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
 * 12. The worksharing loop: thread 0 is given every iteration once, an
 *     empty loop gives nothing, a loop outside a fork goes to the initial
 *     thread, a bad address for the range traps.
 * 13. The single entry, and the barrier, reduction, atomic, critical and
 *     ordered entries, which do nothing.
 * 14. The inquiries of the thread, level and team: outside a fork, in a team,
 *     in a team inside a team, in a team of 1.
 * 15. The settings: the number of threads, dynamic adjustment, the schedule,
 *     the active levels, the limits.
 * 16. omp_get_wtime and omp_get_wtick (a step is a nanosecond).
 * 17. The locks, simple and nestable, and the misuse that stops the run.
 * 18. __zomp_copyprivate is not a built-in; a call of a built-in with other
 *     types than the runtime's is a trap.
 * 19. The object the runtime's ABI mark names: it runs, is one read-only byte,
 *     and a program's own object of the name is used.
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
	expect_log("ask 2", 4, head, 2, 0, two, 2);
	expect_log("ask 8", 4, head, 8, 0, four, 4);
	expect_log("ask 0", 4, head, 0, 0, four, 4);
	expect_log("ask -1", 4, head, -1, 0, four, 4);
	expect_log("ask 3 with a limit of 1", 1, head, 3, 0, one, 1);

	/* A limit larger than an int still limits a request of 2 to 2 (and does not turn negative). */
	expect_log("ask 2 with a huge limit", 0xffffffffU, head, 2, 0, two, 2);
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
 * The declarations of the OpenMP routines the cases below call and of the
 * lock objects, as a list of pieces (each piece is short enough to be a C90
 * string literal; join takes them as separate arguments).
 */
#define OMP_DECLS \
	"declare func $__zomp_ws_loop\n" \
	"declare func $__zomp_ws_next\n" \
	"declare func $__zomp_ws_single\n" \
	"declare func $__zomp_ws_end\n" \
	"declare func $__zomp_barrier\n" \
	"declare func $__zomp_reduce_enter\n" \
	"declare func $__zomp_reduce_exit\n" \
	"declare func $__zomp_atomic_enter\n" \
	"declare func $__zomp_atomic_exit\n", \
	"declare func $__zomp_critical_enter\n", \
	"declare func $__zomp_critical_exit\n" \
	"declare func $__zomp_ordered_enter\n" \
	"declare func $__zomp_ordered_exit\n" \
	"declare func $__zomp_ordered_skip\n" \
	"declare func $__zomp_copyprivate\n" \
	"declare func $omp_get_thread_num\n" \
	"declare func $omp_get_num_threads\n" \
	"declare func $omp_get_max_threads\n", \
	"declare func $omp_set_num_threads\n" \
	"declare func $omp_in_parallel\n", \
	"declare func $omp_get_level\n" \
	"declare func $omp_get_active_level\n" \
	"declare func $omp_get_ancestor_thread_num\n" \
	"declare func $omp_get_team_size\n" \
	"declare func $omp_set_dynamic\n" \
	"declare func $omp_get_dynamic\n" \
	"declare func $omp_set_schedule\n", \
	"declare func $omp_get_schedule\n" \
	"declare func $omp_set_max_active_levels\n" \
	"declare func $omp_get_max_active_levels\n", \
	"declare func $omp_get_supported_active_levels\n" \
	"declare func $omp_get_thread_limit\n" \
	"declare func $omp_get_num_procs\n" \
	"declare func $omp_get_proc_bind\n" \
	"declare func $omp_get_wtime\n", \
	"declare func $omp_get_wtick\n" \
	"declare func $omp_init_lock\n" \
	"declare func $omp_init_lock_with_hint\n" \
	"declare func $omp_destroy_lock\n" \
	"declare func $omp_set_lock\n", \
	"declare func $omp_unset_lock\n" \
	"declare func $omp_test_lock\n" \
	"declare func $omp_init_nest_lock\n" \
	"declare func $omp_init_nest_lock_with_hint\n", \
	"declare func $omp_destroy_nest_lock\n" \
	"declare func $omp_set_nest_lock\n" \
	"declare func $omp_unset_nest_lock\n" \
	"declare func $omp_test_nest_lock\n" \
	"object $lock size 16 align 8 local zero\n" \
	"object $nest size 32 align 8 local zero\n"

/* $rec10(v) appends v + 10 to the log, so that -1 shows as 9. */
#define REC10 \
	"func $rec10 local (i32 v1) -> void {\n" \
	"b0:\n" \
	"  v2 = add.i32 v1, 10\n" \
	"  call.void $rec(i32 v2)\n" \
	"  ret\n" \
	"}\n"

/* The start and end of a region body, and of a main that prints the log. */
#define BODY_OPEN \
	"func $body local (i64 v1, i32 v2) -> void {\n" \
	"b0:\n"
#define BODY_CLOSE \
	"  ret\n" \
	"}\n"
#define MAIN_OPEN \
	"func $main global () -> i32 {\n" \
	"b0:\n"
#define MAIN_CLOSE \
	"  v90 = call.i32 $dump()\n" \
	"  ret v90\n" \
	"}\n"

/* Records the result of a routine with no argument, or with one int argument, plus 10. */
#define Q0(name) \
	"  v20 = call.i32 $" name "()\n" \
	"  call.void $rec10(i32 v20)\n"
#define Q1(name, arg) \
	"  v20 = call.i32 $" name "(i32 " arg ")\n" \
	"  call.void $rec10(i32 v20)\n"

/* A fork of $body with the thread count a main asks for. */
#define FORK_BODY(requested) \
	"  v91 = globaladdr $body\n" \
	"  call.void $__zomp_fork(i64 v91, i64 0, i32 " requested ", i32 0)\n"

/*
 * $loop(count) runs a worksharing loop of count iterations the way a
 * compiled loop does and returns the iterations it was given plus 32 for
 * each range it was given, plus 100 for a range that is not a small number.
 * The range's places start as all ones, so a range written in fewer than 8
 * bytes shows.  It is a list of two pieces for join.
 */
#define WS_LOOP_FUNC \
	"func $loop local (i64 v1) -> i32 {\n" \
	"  slot s0 size 16 align 8 taken\n" \
	"b0:\n" \
	"  v3 = slotaddr s0\n" \
	"  v4 = const.i32 0\n" \
	"  store.i64 [v3+0], 0xffffffffffffffff align 8\n" \
	"  store.i64 [v3+8], 0xffffffffffffffff align 8\n" \
	"  call.void $__zomp_ws_loop(i64 v1, i32 1, i64 0)\n" \
	"  br b1\n" \
	"b1:\n" \
	"  v5 = add.i64 v3, 8\n" \
	"  v6 = call.i32 $__zomp_ws_next(i64 v3, i64 v5)\n" \
	"  cbr v6, b2, b3\n" \
	"b2:\n" \
	"  v7 = load.i64 [v3+0] align 8\n" \
	"  v8 = load.i64 [v3+8] align 8\n", \
	"  v9 = sub.i64 v8, v7\n" \
	"  v10 = trunc.i32.i64 v9\n" \
	"  v4 = add.i32 v4, v10\n" \
	"  v11 = icmp.ugt.i64 v9, 0xffff\n" \
	"  v12 = mul.i32 v11, 100\n" \
	"  v4 = add.i32 v4, v12\n" \
	"  v4 = add.i32 v4, 32\n" \
	"  br b1\n" \
	"b3:\n" \
	"  call.void $__zomp_ws_end(i32 0)\n" \
	"  ret v4\n" \
	"}\n"

/*
 * Runs a program with an omp_team and checks that it exits with the code
 * (and ignores what it printed).
 */
static void
expect_code(
	const char *label,
	unsigned omp_team,
	const char *text,
	int code)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned long before;
	int started;

	before = check_failures;
	ir_interp_options_init(&options);
	options.omp_team = omp_team;
	started = run_program(&options, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, code);
	if (check_failures != before)
		printf("  case: %s\n  status: %d message: %s\n", label, (int)result.status, result.message);

	ir_interp_result_free(&result);
}

/*
 * Reads and verifies a program that cannot be started and checks that the
 * run is refused with an error that holds the part.
 */
static void
expect_refused(
	const char *label,
	const char *text,
	const char *message_part)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_interp_options options;
	struct ir_interp_result result;
	FILE *log;
	char *log_text;
	size_t log_size;
	int parsed;
	int verified;
	int ran;

	/* The diagnostics go to memory. */
	log_text = NULL;
	log_size = 0;
	log = open_memstream(&log_text, &log_size);
	CHECK(log != NULL);
	if (log == NULL)
		return;

	zc_diag_init(&diag, "test_interp_omp", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(text, strlen(text), "test.ir", &module);
	CHECK_I64(parsed, 0);
	verified = -1;
	if (parsed == 0) {
		verified = ir_verify(&module, &diag);
		CHECK_I64(verified, 0);
	}

	/* Runs it: the start is refused with one error. */
	if (parsed == 0 && verified == 0) {
		ir_interp_options_init(&options);
		ran = ir_interp_run(&module, &options, &result);
		CHECK_I64(ran, -1);
		CHECK_U64(diag.error_count, 1);
		ir_interp_result_free(&result);
		fflush(log);
		CHECK(strstr(log_text, message_part) != NULL);
		if (strstr(log_text, message_part) == NULL)
			printf("  case: %s\n  diagnostics: %s\n", label, log_text);
	}

	ir_module_free(&module);
	fclose(log);
	free(log_text);
}

/*
 * Checks the worksharing entries: a loop goes to thread 0 once, an empty
 * loop gives nothing, and a loop outside a fork goes to the initial thread.
 */
static void
test_worksharing(void)
{
	static const unsigned char five[] = { 42, 0, 0, 0 };
	static const unsigned char zero[] = { 0, 0, 0, 0 };
	static const unsigned char alone[] = { 42 };
	static const unsigned char two_loops[] = { 35, 37, 0, 0, 0, 0, 0, 0 };
	static const unsigned char empty_next[] = { 0 };
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	join(head, sizeof(head), DECLS, OMP_DECLS, FORK_DECL, REC, REC10, DUMP_HEAD, DUMP_TAIL, WS_LOOP_FUNC, (const char *)NULL);

	/*
	 * Expected from [OMP52] 11.5 (printed page 247) and 10.1.1 (printed page 226): the
	 * iterations of the loop are divided among the threads of the team;
	 * the threads run one after another here, so thread 0 is given all
	 * 10 in one range: it returns 10 + 32 = 42 (10 iterations, one range)
	 * and the other threads are given nothing and return 0.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  v3 = call.i32 $loop(i64 10)\n",
		"  call.void $rec(i32 v3)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("loop of 10", 4, 100000, text, five, 4);

	/*
	 * Expected from [OMP52] 11.5 (printed page 247): a loop with no
	 * iterations gives every thread no range, so every thread returns 0
	 * (not even one empty range).
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  v3 = call.i32 $loop(i64 0)\n",
		"  call.void $rec(i32 v3)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("loop of 0", 4, 100000, text, zero, 4);

	/*
	 * Expected from [OMP52] 11.5 (printed page 247) and 10.1 (printed page 223): a
	 * worksharing loop outside a parallel region binds to the initial
	 * thread, a team of 1, which is given all 10 iterations: 42.
	 */
	join(text, sizeof(text), head,
		MAIN_OPEN,
		"  v3 = call.i32 $loop(i64 10)\n",
		"  call.void $rec(i32 v3)\n",
		MAIN_CLOSE,
		(const char *)NULL);
	expect_output("loop outside a fork", 4, 100000, text, alone, 1);

	/*
	 * Expected from [OMP52] 11.5 (printed page 247): each loop of a thread starts afresh.
	 * Thread 0 is given the 3 iterations of the first loop (3 + 32 = 35)
	 * and then the 5 of the second (5 + 32 = 37); the other threads are
	 * given nothing from either.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  v3 = call.i32 $loop(i64 3)\n",
		"  call.void $rec(i32 v3)\n",
		"  v4 = call.i32 $loop(i64 5)\n",
		"  call.void $rec(i32 v4)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v5 = call.i32 $dump()\n",
		"  ret v5\n",
		"}\n",
		(const char *)NULL);
	expect_output("two loops", 4, 100000, text, two_loops, 8);

	/*
	 * An address the range cannot be written to stops the run with the
	 * trap of a store out of bounds, whether the first or the second
	 * address is the bad one.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  call.void $__zomp_ws_loop(i64 5, i32 1, i64 0)\n",
		"  v3 = call.i32 $__zomp_ws_next(i64 16, i64 24)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("next to bad addresses", 4, 100000, text, IR_INTERP_TRAP, "store out of bounds");
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  call.void $__zomp_ws_loop(i64 5, i32 1, i64 0)\n",
		"  v3 = globaladdr $k\n",
		"  v4 = call.i32 $__zomp_ws_next(i64 v3, i64 16)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("next to a small object", 4, 100000, text, IR_INTERP_TRAP, "store out of bounds");
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  call.void $__zomp_ws_loop(i64 5, i32 1, i64 0)\n",
		"  v3 = globaladdr $log\n",
		"  v4 = call.i32 $__zomp_ws_next(i64 v3, i64 16)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("next to a bad end", 4, 100000, text, IR_INTERP_TRAP, "store out of bounds");

	join(text, sizeof(text), head,
		BODY_OPEN,
		"  call.void $__zomp_ws_loop(i64 5, i32 1, i64 0)\n",
		"  v3 = globaladdr $k\n",
		"  v4 = globaladdr $log\n",
		"  v5 = call.i32 $__zomp_ws_next(i64 v3, i64 v4)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("next to a small begin", 4, 100000, text, IR_INTERP_TRAP, "store out of bounds");

	/* An empty loop writes nothing, so bad addresses are not touched, and the call returns 0. */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  call.void $__zomp_ws_loop(i64 0, i32 1, i64 0)\n",
		"  v3 = call.i32 $__zomp_ws_next(i64 16, i64 24)\n",
		"  call.void $rec(i32 v3)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("1"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("next of an empty loop", 4, 100000, text, empty_next, 1);
}

/*
 * Checks the single entry and the entries that do nothing.
 */
static void
test_single_and_nothing(void)
{
	static const unsigned char single[] = { 1, 0, 0, 0 };
	static const unsigned char same[] = { 7, 8, 7, 8, 7, 8, 7, 8 };
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	join(head, sizeof(head), DECLS, OMP_DECLS, FORK_DECL, REC, REC10, DUMP_HEAD, DUMP_TAIL, (const char *)NULL);

	/*
	 * Expected from [OMP52] 11.1 (printed page 240): one thread of the
	 * team runs a single construct; here thread 0 does, so the call is 1
	 * for thread 0 and 0 for the others.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  v3 = call.i32 $__zomp_ws_single()\n",
		"  call.void $rec(i32 v3)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("single", 4, 0, text, single, 4);

	/*
	 * Expected from [OMP52] 15.3 (printed page 301), 15.2 (printed page 299),
	 * 15.8.4 (printed page 311) and 15.10 (printed page 328): where the
	 * threads run one after another the entries have nothing to wait for or protect, so a thread records 7,
	 * calls every entry and records 8, and nothing else happens.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		"  call.void $rec(i32 7)\n",
		"  call.void $__zomp_ws_end(i32 1)\n",
		"  call.void $__zomp_barrier()\n",
		"  call.void $__zomp_reduce_enter()\n",
		"  call.void $__zomp_reduce_exit()\n",
		"  call.void $__zomp_atomic_enter()\n",
		"  call.void $__zomp_atomic_exit()\n",
		"  call.void $__zomp_critical_enter(i64 0, i64 0)\n",
		"  call.void $__zomp_critical_exit(i64 0)\n",
		"  call.void $__zomp_ordered_enter(i64 5)\n",
		"  call.void $__zomp_ordered_exit(i64 5)\n",
		"  call.void $__zomp_ordered_skip(i64 5)\n",
		"  call.void $rec(i32 8)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("entries that do nothing", 4, 0, text, same, 8);
}

/*
 * Checks the thread, level and team inquiries outside a fork, in a fork,
 * in a fork inside a fork and in a team of 1.
 */
static void
test_levels(void)
{
	static const unsigned char outside[] = { 10, 11, 10, 10, 10, 10, 11, 9, 9, 9 };
	static const unsigned char nested[] = {
		11, 10, 12, 11, 10, 14, 11, 10,
		11, 10, 12, 11, 11, 14, 11, 10,
		11, 10, 12, 11, 12, 14, 11, 10,
		11, 10, 12, 11, 13, 14, 11, 10
	};
	static const unsigned char one[] = { 10, 11, 10, 10, 11, 10, 11 };
	static const unsigned char in_one[] = {
		12, 11, 10, 11, 14, 10,
		12, 11, 10, 11, 14, 11,
		12, 11, 10, 11, 14, 12,
		12, 11, 10, 11, 14, 13
	};
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	join(head, sizeof(head), DECLS, OMP_DECLS, FORK_DECL, REC, REC10, DUMP_HEAD, DUMP_TAIL, (const char *)NULL);

	/*
	 * Expected from [OMP52] 18.2.2, 18.2.4, 18.2.5, 18.2.17, 18.2.18,
	 * 18.2.19, 18.2.20 (printed pages 349 to 362): outside any parallel region the
	 * initial thread is thread 0 of a team of 1, not in a parallel
	 * region, at level 0 and active level 0; the ancestor at level 0 is
	 * thread 0 and the team at level 0 has 1 thread; levels 1 and -1 are
	 * outside 0 .. level, so -1.  (Each value is recorded plus 10.)
	 */
	join(text, sizeof(text), head,
		MAIN_OPEN,
		Q0("omp_get_thread_num"),
		Q0("omp_get_num_threads"),
		Q0("omp_in_parallel"),
		Q0("omp_get_level"),
		Q0("omp_get_active_level"),
		Q1("omp_get_ancestor_thread_num", "0"),
		Q1("omp_get_team_size", "0"),
		Q1("omp_get_ancestor_thread_num", "1"),
		Q1("omp_get_team_size", "1"),
		Q1("omp_get_team_size", "-1"),
		MAIN_CLOSE,
		(const char *)NULL);
	expect_output("levels outside", 4, 0, text, outside, 10);

	/*
	 * Expected from the same sections: in a team of 4 each thread t is at
	 * level 1 and active level 1, in a parallel region; the ancestor at
	 * level 1 is itself (t), the team at level 1 has 4 threads, and level
	 * 2 is deeper than the current level, so -1.  Recorded: level,
	 * active level, ancestor(1), team_size(1), team_size(2),
	 * in_parallel, thread number, each plus 10.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		Q0("omp_get_level"),
		Q0("omp_get_active_level"),
		Q1("omp_get_ancestor_thread_num", "1"),
		Q1("omp_get_team_size", "1"),
		Q1("omp_get_team_size", "2"),
		Q0("omp_in_parallel"),
		Q0("omp_get_thread_num"),
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	{
		/* Per thread t: level 1, active 1, ancestor t, team_size 4, team_size(2) -1, in parallel 1, thread t. */
		static const unsigned char want[] = {
			11, 11, 10, 14, 9, 11, 10,
			11, 11, 11, 14, 9, 11, 11,
			11, 11, 12, 14, 9, 11, 12,
			11, 11, 13, 14, 9, 11, 13
		};

		expect_output("levels in a team", 4, 0, text, want, 28);
	}

	/*
	 * Expected from the same sections: a region inside an active region
	 * has a team of 1 (max-active-levels is 1) that is not active.  There
	 * the thread is 0 of 1 at level 2 and active level 1; the ancestor at
	 * level 1 is the outer thread t and the team at level 1 has 4
	 * threads (the active region); level 2 is the thread itself, 0, in a
	 * team of 1.  Recorded: threads in the team, thread, level, active
	 * level, ancestor(1), team_size(1), team_size(2), ancestor(2).
	 */
	join(text, sizeof(text), head,
		"func $inner local (i64 v1, i32 v2) -> void {\n",
		"b0:\n",
		Q0("omp_get_num_threads"),
		Q0("omp_get_thread_num"),
		Q0("omp_get_level"),
		Q0("omp_get_active_level"),
		Q1("omp_get_ancestor_thread_num", "1"),
		Q1("omp_get_team_size", "1"),
		Q1("omp_get_team_size", "2"),
		Q1("omp_get_ancestor_thread_num", "2"),
		"  ret\n",
		"}\n",
		BODY_OPEN,
		"  v3 = globaladdr $inner\n",
		"  call.void $__zomp_fork(i64 v3, i64 0, i32 0, i32 0)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("0"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("levels nested", 4, 0, text, nested, 32);

	/*
	 * Expected from [OMP52] 18.2.2 (printed page 349) and 18.2.20
	 * (printed page 362): a team of 1 is not active, so in it omp_in_parallel is 0 and the active level 0, with
	 * the level 1; the thread is 0, the ancestor at level 1 is 0 and the
	 * team at level 1 has 1 thread.  Recorded: in_parallel, level, active
	 * level, thread, team_size(1), ancestor(1), num_threads.
	 */
	join(text, sizeof(text), head,
		BODY_OPEN,
		Q0("omp_in_parallel"),
		Q0("omp_get_level"),
		Q0("omp_get_active_level"),
		Q0("omp_get_thread_num"),
		Q1("omp_get_team_size", "1"),
		Q1("omp_get_ancestor_thread_num", "1"),
		Q0("omp_get_num_threads"),
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("1"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("levels in a team of 1", 4, 0, text, one, 7);

	/*
	 * Expected from the same sections: a region of 4 threads inside a
	 * team of 1 is the active region, at level 2 with active level 1; the
	 * ancestor at level 1 is 0 and its team has 1 thread (level 1 is not
	 * active); the team at level 2 has 4 threads and the ancestor at
	 * level 2 is the thread t.  Recorded: level, active level,
	 * ancestor(1), team_size(1), team_size(2), ancestor(2).
	 */
	join(text, sizeof(text), head,
		"func $inner local (i64 v1, i32 v2) -> void {\n",
		"b0:\n",
		Q0("omp_get_level"),
		Q0("omp_get_active_level"),
		Q1("omp_get_ancestor_thread_num", "1"),
		Q1("omp_get_team_size", "1"),
		Q1("omp_get_team_size", "2"),
		Q1("omp_get_ancestor_thread_num", "2"),
		"  ret\n",
		"}\n",
		BODY_OPEN,
		"  v3 = globaladdr $inner\n",
		"  call.void $__zomp_fork(i64 v3, i64 0, i32 0, i32 0)\n",
		BODY_CLOSE,
		"func $main global () -> i32 {\n",
		"b0:\n",
		FORK_BODY("1"),
		"  v4 = call.i32 $dump()\n",
		"  ret v4\n",
		"}\n",
		(const char *)NULL);
	expect_output("levels in a team inside a team of 1", 4, 0, text, in_one, 24);

	/* A program's own omp_get_level is called in place of the built-in. */
	join(text, sizeof(text), DECLS, REC, DUMP_HEAD, DUMP_TAIL,
		"func $omp_get_level global () -> i32 {\n",
		"b0:\n",
		"  ret 77\n",
		"}\n",
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = call.i32 $omp_get_level()\n",
		"  call.void $rec(i32 v1)\n",
		"  v2 = call.i32 $dump()\n",
		"  ret v2\n",
		"}\n",
		(const char *)NULL);
	{
		static const unsigned char own[] = { 77 };

		expect_output("defined omp_get_level", 4, 0, text, own, 1);
	}
}

/*
 * Checks the setters and getters of the settings.
 */
static void
test_settings(void)
{
	static const unsigned char threads[] = { 14, 12, 12, 12, 0, 1 };
	static const unsigned char dynamic[] = { 10, 11, 10, 11 };
	static const unsigned char schedule[] = {
		11, 10, 10,
		12, 10, 13,
		12, 10, 13,
		11, 10, 10,
		13, 10, 10,
		14, 10, 10,
		14, 10, 10,
		14, 10, 10,
		12, 11, 15,
		12, 10, 11
	};
	static const unsigned char levels[] = { 11, 11, 11, 10, 0 };
	static const unsigned char misc[] = { 11, 14, 14, 10 };
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	join(head, sizeof(head), DECLS, OMP_DECLS, FORK_DECL, REC, REC10, DUMP_HEAD, DUMP_TAIL, BODY_NUMBER, (const char *)NULL);

	/*
	 * Expected from [OMP52] 18.2.1 and 18.2.3 (printed pages 348, 350):
	 * omp_get_max_threads reports the first element of nthreads-var, 4
	 * here; omp_set_num_threads(2) makes it 2 and the next region has 2
	 * threads.  A value below 1 leaves the variable as it is
	 * (implementation-defined; the rule here is to leave it).  Recorded
	 * plus 10: 4, 2, 2 (after 0), 2 (after -3), then the thread numbers
	 * of the region, 0 and 1 (raw).
	 */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		Q0("omp_get_max_threads"),
		"  call.void $omp_set_num_threads(i32 2)\n",
		Q0("omp_get_max_threads"),
		"  call.void $omp_set_num_threads(i32 0)\n",
		Q0("omp_get_max_threads"),
		"  call.void $omp_set_num_threads(i32 -3)\n",
		Q0("omp_get_max_threads"),
		FORK_BODY("0"),
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("set_num_threads", 4, 0, text, threads, 6);

	/*
	 * Expected from [OMP52] 18.2.6 and 18.2.7 (printed page 352): dyn-var starts false; a
	 * nonzero value sets it and omp_get_dynamic reports 1; 0 clears it.
	 */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		Q0("omp_get_dynamic"),
		"  call.void $omp_set_dynamic(i32 5)\n",
		Q0("omp_get_dynamic"),
		"  call.void $omp_set_dynamic(i32 0)\n",
		Q0("omp_get_dynamic"),
		"  call.void $omp_set_dynamic(i32 -1)\n",
		Q0("omp_get_dynamic"),
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("dynamic", 4, 0, text, dynamic, 4);

	/*
	 * Expected from [OMP52] 18.2.11 and 18.2.12 (printed pages 355, 356)
	 * with omp.h: run-sched-var starts static with the default chunk; a
	 * known kind and a chunk are kept, a chunk below 1 and the auto kind
	 * report the default chunk 0, an unknown kind leaves the variable
	 * alone, and the monotonic bit is kept with the kind.  Each get is
	 * recorded as three numbers plus 10: kind & 7, whether the monotonic
	 * (sign) bit is set, and the chunk.
	 */
#define SCHED_SHOW \
	"  call.void $omp_get_schedule(i64 v50, i64 v51)\n" \
	"  v52 = load.i32 [v50+0] align 4\n" \
	"  v53 = and.i32 v52, 7\n" \
	"  call.void $rec10(i32 v53)\n" \
	"  v54 = icmp.slt.i32 v52, 0\n" \
	"  call.void $rec10(i32 v54)\n" \
	"  v55 = load.i32 [v50+4] align 4\n" \
	"  call.void $rec10(i32 v55)\n"
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"  slot s0 size 8 align 4 taken\n",
		"b0:\n",
		"  v50 = slotaddr s0\n",
		"  v51 = add.i64 v50, 4\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 2, i32 3)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 9, i32 7)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 1, i32 0)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 3, i32 -5)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 4, i32 7)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 0, i32 2)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 5, i32 2)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 0x80000002, i32 5)\n",
		SCHED_SHOW,
		"  call.void $omp_set_schedule(i32 2, i32 1)\n",
		SCHED_SHOW,
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
#undef SCHED_SHOW
	expect_output("schedule", 4, 0, text, schedule, 30);

	/*
	 * Expected from [OMP52] 18.2.15 and 18.2.16 (printed pages 358, 359)
	 * with omp.h: the levels
	 * that can be active are 1 here, so max-active-levels starts at 1,
	 * a larger value is cut to 1 and a negative one leaves it alone; 0
	 * is kept and then a region has a team of 1 thread (thread 0 only).
	 * Recorded plus 10: 1, 1 (after 5), 1 (after -1), 0 (after 0), then
	 * the thread numbers of the region (raw), only 0.
	 */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		Q0("omp_get_max_active_levels"),
		"  call.void $omp_set_max_active_levels(i32 5)\n",
		Q0("omp_get_max_active_levels"),
		"  call.void $omp_set_max_active_levels(i32 -1)\n",
		Q0("omp_get_max_active_levels"),
		"  call.void $omp_set_max_active_levels(i32 0)\n",
		Q0("omp_get_max_active_levels"),
		FORK_BODY("0"),
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("max active levels", 4, 0, text, levels, 5);

	/*
	 * Expected from [OMP52] 18.2.13, 18.2.14, 18.7.1 and 18.3.1 (printed
	 * pages 357, 358, 381, 363) with omp.h: the supported active levels are 1, the thread limit is the largest team
	 * (4, whatever omp_set_num_threads does), the number of processors is
	 * that number too here, and no affinity (omp_proc_bind_false, 0).
	 * Plus 10.
	 */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  call.void $omp_set_num_threads(i32 2)\n",
		Q0("omp_get_supported_active_levels"),
		Q0("omp_get_thread_limit"),
		Q0("omp_get_num_procs"),
		Q0("omp_get_proc_bind"),
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("limits", 4, 0, text, misc, 4);
}

/*
 * Checks the clock: a step is one nanosecond.
 */
static void
test_clock(void)
{
	/*
	 * Expected from [OMP52] 18.10.1 and 18.10.2 (printed pages 413, 414), with the rule
	 * that a step is one nanosecond: omp_get_wtime is the number of steps run so far over
	 * 10^9 seconds and omp_get_wtick is 1 / 10^9.  The first call is
	 * step 1 (a step is counted before the instruction runs) and the
	 * second step 7 (after five more instructions).  The doubles are
	 * those nearest 1e-9 (0x3e112e0be826d695) and 7e-9
	 * (0x3e3e1094d643f784), which a correctly rounded division gives; the
	 * program compares bits and returns the number of matches, 3.
	 */
	static const char matches[] =
		"declare func $omp_get_wtime\n"
		"declare func $omp_get_wtick\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.f64 $omp_get_wtime()\n"
		"  v2 = const.i32 0\n"
		"  v3 = const.i32 0\n"
		"  v4 = const.i32 0\n"
		"  v5 = const.i32 0\n"
		"  v6 = const.i32 0\n"
		"  v7 = call.f64 $omp_get_wtime()\n"
		"  v8 = call.f64 $omp_get_wtick()\n"
		"  v9 = const.f64 0x3e112e0be826d695\n"
		"  v10 = fcmp.feq.f64 v1, v9\n"
		"  v11 = const.f64 0x3e3e1094d643f784\n"
		"  v12 = fcmp.feq.f64 v7, v11\n"
		"  v13 = fcmp.feq.f64 v8, v9\n"
		"  v14 = add.i32 v10, v12\n"
		"  v15 = add.i32 v14, v13\n"
		"  ret v15\n"
		"}\n";
	static const char wrong[] =
		"declare func $omp_get_wtime\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i32 $omp_get_wtime()\n"
		"  ret v1\n"
		"}\n";

	expect_code("clock", 4, matches, 3);

	/* A declaration whose result is not a double is not the built-in. */
	expect_end("wtime as an int", 4, 0, wrong, IR_INTERP_TRAP, "built-in omp_get_wtime called with the wrong types");
}

/*
 * Checks the lock routines.
 */
static void
test_locks(void)
{
	static const unsigned char simple[] = { 11, 10, 5 };
	static const unsigned char nest[] = { 14, 5 };
	static const unsigned char hints[] = { 11, 11 };
	static const unsigned char other_takes[] = { 11 };
	static const unsigned char other_fails[] = { 10 };
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	join(head, sizeof(head), DECLS, OMP_DECLS, FORK_DECL, REC, REC10, DUMP_HEAD, DUMP_TAIL, (const char *)NULL);

	/*
	 * Expected from [OMP52] 18.9.1 to 18.9.6 (printed pages 405 to 412) and omp.h: a
	 * lock starts unlocked; omp_test_lock takes it and reports 1, a
	 * second test reports 0; after the unset it can be set, unset and
	 * destroyed.  Recorded plus 10: 1, 0, then 5 raw to show the end.
	 */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = globaladdr $lock\n",
		"  call.void $omp_init_lock(i64 v1)\n",
		"  v2 = call.i32 $omp_test_lock(i64 v1)\n",
		"  call.void $rec10(i32 v2)\n",
		"  v3 = call.i32 $omp_test_lock(i64 v1)\n",
		"  call.void $rec10(i32 v3)\n",
		"  call.void $omp_unset_lock(i64 v1)\n",
		"  call.void $omp_set_lock(i64 v1)\n",
		"  call.void $omp_unset_lock(i64 v1)\n",
		"  call.void $omp_destroy_lock(i64 v1)\n",
		"  call.void $rec(i32 5)\n",
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("simple lock", 4, 0, text, simple, 3);

	/*
	 * Expected from the same sections: the owner of a nestable lock may
	 * set it again, each set adds 1 to the count, and omp_test_nest_lock
	 * reports the new count, here 4 after three sets; four unsets bring
	 * the count to 0 and the lock is free.  Recorded plus 10: 4, then 5
	 * raw.
	 */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = globaladdr $nest\n",
		"  call.void $omp_init_nest_lock(i64 v1)\n",
		"  call.void $omp_set_nest_lock(i64 v1)\n",
		"  call.void $omp_set_nest_lock(i64 v1)\n",
		"  call.void $omp_set_nest_lock(i64 v1)\n",
		"  v2 = call.i32 $omp_test_nest_lock(i64 v1)\n",
		"  call.void $rec10(i32 v2)\n",
		"  call.void $omp_unset_nest_lock(i64 v1)\n",
		"  call.void $omp_unset_nest_lock(i64 v1)\n",
		"  call.void $omp_unset_nest_lock(i64 v1)\n",
		"  call.void $omp_unset_nest_lock(i64 v1)\n",
		"  call.void $omp_destroy_nest_lock(i64 v1)\n",
		"  call.void $rec(i32 5)\n",
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("nest lock", 4, 0, text, nest, 2);

	/* The hint forms make the lock the same way: the first test takes the lock (1). */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = globaladdr $lock\n",
		"  call.void $omp_init_lock_with_hint(i64 v1, i32 2)\n",
		"  v2 = call.i32 $omp_test_lock(i64 v1)\n",
		"  call.void $rec10(i32 v2)\n",
		"  v3 = globaladdr $nest\n",
		"  call.void $omp_init_nest_lock_with_hint(i64 v3, i32 8)\n",
		"  v4 = call.i32 $omp_test_nest_lock(i64 v3)\n",
		"  call.void $rec10(i32 v4)\n",
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	expect_output("lock with a hint", 4, 0, text, hints, 2);

	/*
	 * Expected from [OMP52] 18.9.6 (printed page 412): a nestable lock is owned by a thread;
	 * another thread's test reports 0 while it is held and takes it (the
	 * count 1) while it is free.  Thread 0 sets the lock (or does not),
	 * thread 1 tests and records the result plus 10.
	 */
#define NEST_BODY(thread0, thread1) \
	"func $body local (i64 v1, i32 v2) -> void {\n" \
	"b0:\n" \
	"  v3 = icmp.eq.i32 v2, 0\n" \
	"  cbr v3, b1, b2\n" \
	"b1:\n" \
	"  v4 = globaladdr $nest\n" \
	thread0 \
	"  ret\n" \
	"b2:\n" \
	"  v4 = globaladdr $nest\n" \
	thread1 \
	"  ret\n" \
	"}\n"
#define NEST_MAIN \
	"func $main global () -> i32 {\n" \
	"b0:\n" \
	"  v1 = globaladdr $nest\n" \
	"  call.void $omp_init_nest_lock(i64 v1)\n" \
	FORK_BODY("2") \
	"  v90 = call.i32 $dump()\n" \
	"  ret v90\n" \
	"}\n"
#define RECORD_TEST \
	"  v5 = call.i32 $omp_test_nest_lock(i64 v4)\n" \
	"  call.void $rec10(i32 v5)\n"
	join(text, sizeof(text), head,
		NEST_BODY("  call.void $omp_set_nest_lock(i64 v4)\n", RECORD_TEST),
		NEST_MAIN,
		(const char *)NULL);
	expect_output("test of another thread's lock", 4, 0, text, other_fails, 1);
	join(text, sizeof(text), head,
		NEST_BODY("", RECORD_TEST),
		NEST_MAIN,
		(const char *)NULL);
	expect_output("test of a free lock by another thread", 4, 0, text, other_takes, 1);

	/*
	 * Expected from [OMP52] 18.9.4 to 18.9.6 (printed pages 409 to 412): a
	 * thread that is not the first can own a nestable lock: thread 1 sets
	 * it, tests it (the count is then 2) and unsets it twice.  Thread 1
	 * records the test's result plus 10: 12.
	 */
	join(text, sizeof(text), head,
		"func $body local (i64 v1, i32 v2) -> void {\n",
		"b0:\n",
		"  v3 = icmp.eq.i32 v2, 1\n",
		"  cbr v3, b1, b2\n",
		"b1:\n",
		"  v4 = globaladdr $nest\n",
		"  call.void $omp_set_nest_lock(i64 v4)\n",
		"  v5 = call.i32 $omp_test_nest_lock(i64 v4)\n",
		"  call.void $rec10(i32 v5)\n",
		"  call.void $omp_unset_nest_lock(i64 v4)\n",
		"  call.void $omp_unset_nest_lock(i64 v4)\n",
		"  ret\n",
		"b2:\n",
		"  ret\n",
		"}\n",
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = globaladdr $nest\n",
		"  call.void $omp_init_nest_lock(i64 v1)\n",
		FORK_BODY("2"),
		"  v90 = call.i32 $dump()\n",
		"  ret v90\n",
		"}\n",
		(const char *)NULL);
	{
		static const unsigned char owned[] = { 12 };

		expect_output("nest lock owned by thread 1", 4, 0, text, owned, 1);
	}

	/*
	 * A thread that sets a lock another thread holds would wait for ever,
	 * since that thread does not run again; and a thread that unsets a
	 * lock it does not hold has not set it.
	 */
	join(text, sizeof(text), head,
		NEST_BODY("  call.void $omp_set_nest_lock(i64 v4)\n", "  call.void $omp_set_nest_lock(i64 v4)\n"),
		NEST_MAIN,
		(const char *)NULL);
	expect_end("set of another thread's lock", 4, 0, text, IR_INTERP_TRAP, "omp_set_lock would wait forever");
	join(text, sizeof(text), head,
		NEST_BODY("  call.void $omp_set_nest_lock(i64 v4)\n", "  call.void $omp_unset_nest_lock(i64 v4)\n"),
		NEST_MAIN,
		(const char *)NULL);
	expect_end("unset of another thread's lock", 4, 0, text, IR_INTERP_TRAP, "omp_unset_lock of a lock that is not set");
#undef NEST_BODY
#undef NEST_MAIN
#undef RECORD_TEST

	/*
	 * Misuse the specification leaves undefined stops the run with a
	 * trap: a lock not made yet, a set of a lock this thread holds (it
	 * would wait for ever), an unset of a free lock and a destroy of a
	 * held lock; for both kinds of lock.
	 */
#define LOCK_MAIN(operations) \
	"func $main global () -> i32 {\n" \
	"b0:\n" \
	"  v1 = globaladdr $lock\n" \
	"  v2 = globaladdr $nest\n" \
	operations \
	"  ret 0\n" \
	"}\n"
	join(text, sizeof(text), head, LOCK_MAIN("  call.void $omp_set_lock(i64 v1)\n"), (const char *)NULL);
	expect_end("set before init", 4, 0, text, IR_INTERP_TRAP, "omp lock used before omp_init_lock");
	join(text, sizeof(text), head, LOCK_MAIN("  v3 = call.i32 $omp_test_lock(i64 v1)\n"), (const char *)NULL);
	expect_end("test before init", 4, 0, text, IR_INTERP_TRAP, "omp lock used before omp_init_lock");
	join(text, sizeof(text), head, LOCK_MAIN("  call.void $omp_set_nest_lock(i64 v2)\n"), (const char *)NULL);
	expect_end("nest set before init", 4, 0, text, IR_INTERP_TRAP, "omp lock used before omp_init_lock");
	join(text, sizeof(text), head,
		LOCK_MAIN("  call.void $omp_init_lock(i64 v1)\n  call.void $omp_set_lock(i64 v1)\n  call.void $omp_set_lock(i64 v1)\n"),
		(const char *)NULL);
	expect_end("second set", 4, 0, text, IR_INTERP_TRAP, "omp_set_lock would wait forever");
	join(text, sizeof(text), head,
		LOCK_MAIN("  call.void $omp_init_lock(i64 v1)\n  call.void $omp_unset_lock(i64 v1)\n"),
		(const char *)NULL);
	expect_end("unset of a free lock", 4, 0, text, IR_INTERP_TRAP, "omp_unset_lock of a lock that is not set");
	join(text, sizeof(text), head,
		LOCK_MAIN("  call.void $omp_init_nest_lock(i64 v2)\n  call.void $omp_unset_nest_lock(i64 v2)\n"),
		(const char *)NULL);
	expect_end("nest unset of a free lock", 4, 0, text, IR_INTERP_TRAP, "omp_unset_lock of a lock that is not set");
	join(text, sizeof(text), head,
		LOCK_MAIN("  call.void $omp_init_lock(i64 v1)\n  call.void $omp_set_lock(i64 v1)\n  call.void $omp_destroy_lock(i64 v1)\n"),
		(const char *)NULL);
	expect_end("destroy of a held lock", 4, 0, text, IR_INTERP_TRAP, "omp_destroy_lock of a locked lock");
	join(text, sizeof(text), head,
		LOCK_MAIN("  call.void $omp_init_nest_lock(i64 v2)\n  call.void $omp_set_nest_lock(i64 v2)\n  call.void $omp_destroy_nest_lock(i64 v2)\n"),
		(const char *)NULL);
	expect_end("destroy of a held nest lock", 4, 0, text, IR_INTERP_TRAP, "omp_destroy_lock of a locked lock");
	join(text, sizeof(text), head,
		LOCK_MAIN("  call.void $omp_init_lock(i64 v1)\n  call.void $omp_destroy_lock(i64 v1)\n  call.void $omp_set_lock(i64 v1)\n"),
		(const char *)NULL);
	expect_end("set after destroy", 4, 0, text, IR_INTERP_TRAP, "omp lock used before omp_init_lock");

	/* A lock at an address that is not memory stops the run like any store. */
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  call.void $omp_init_lock(i64 16)\n",
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("lock at a bad address", 4, 0, text, IR_INTERP_TRAP, "store out of bounds");
#undef LOCK_MAIN
}

/*
 * Checks the entries the interpreter does not run, the types of the calls
 * and the runtime's ABI mark.
 */
static void
test_types_and_mark(void)
{
	char head[TEXT_SIZE];
	char text[TEXT_SIZE];

	/* __zomp_copyprivate has no meaning where the threads do not run together: it is not a built-in. */
	join(text, sizeof(text), DECLS, OMP_DECLS,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  call.void $__zomp_copyprivate(i64 0, i64 0, i32 0)\n",
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("copyprivate", 4, 0, text, IR_INTERP_TRAP, "undefined function");

	/* A call with the wrong number of arguments, or the wrong type of result or argument, is a trap. */
	join(head, sizeof(head), DECLS, OMP_DECLS, (const char *)NULL);
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = call.i32 $__zomp_thread_num(i32 1)\n",
		"  ret v1\n",
		"}\n",
		(const char *)NULL);
	expect_end("thread_num with an argument", 4, 0, text, IR_INTERP_TRAP, "built-in __zomp_thread_num called with the wrong types");
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = call.i64 $__zomp_team_size()\n",
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("team_size as i64", 4, 0, text, IR_INTERP_TRAP, "built-in __zomp_team_size called with the wrong types");
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = call.i32 $omp_get_team_size()\n",
		"  ret v1\n",
		"}\n",
		(const char *)NULL);
	expect_end("team_size without its argument", 4, 0, text, IR_INTERP_TRAP, "built-in omp_get_team_size called with the wrong types");
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  call.void $omp_set_num_threads(i64 2)\n",
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("set_num_threads with a long", 4, 0, text, IR_INTERP_TRAP, "built-in omp_set_num_threads called with the wrong types");
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  call.void $omp_get_thread_num()\n",
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("get_thread_num as void", 4, 0, text, IR_INTERP_TRAP, "built-in omp_get_thread_num called with the wrong types");
	join(text, sizeof(text), head,
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = call.i32 $__zomp_ws_next(i32 0, i32 0)\n",
		"  ret 0\n",
		"}\n",
		(const char *)NULL);
	expect_end("ws_next with ints", 4, 0, text, IR_INTERP_TRAP, "built-in __zomp_ws_next called with the wrong types");
}

/*
 * Checks the object a module with an outlined region refers to.
 */
static void
test_abi_mark(void)
{
	/*
	 * The runtime defines __zomp_abi_v1; a module that refers to it (an
	 * object that points at it, kept) must run: the interpreter provides
	 * the object.
	 */
	static const char refer[] =
		"declare object $__zomp_abi_v1\n"
		"object $__zomp_abi_v1.ref size 8 align 8 local keep {\n"
		"  ptr $__zomp_abi_v1+0\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  ret 7\n"
		"}\n";
	static const char read_it[] =
		"declare object $__zomp_abi_v1\n"
		"object $__zomp_abi_v1.ref size 8 align 8 local keep {\n"
		"  ptr $__zomp_abi_v1+0\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $__zomp_abi_v1\n"
		"  v2 = load.i8 [v1+0] align 1\n"
		"  v3 = zext.i32.i8 v2\n"
		"  v4 = globaladdr $__zomp_abi_v1.ref\n"
		"  v5 = load.i64 [v4+0] align 8\n"
		"  v6 = icmp.eq.i64 v5, v1\n"
		"  v7 = add.i32 v3, v6\n"
		"  v8 = mul.i32 v7, 5\n"
		"  ret v8\n"
		"}\n";
	static const char store_it[] =
		"declare object $__zomp_abi_v1\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $__zomp_abi_v1\n"
		"  store.i8 [v1+0], 1 align 1\n"
		"  ret 0\n"
		"}\n";
	static const char past_it[] =
		"declare object $__zomp_abi_v1\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $__zomp_abi_v1\n"
		"  v2 = load.i8 [v1+1] align 1\n"
		"  ret 0\n"
		"}\n";
	static const char other[] =
		"declare object $other\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $other\n"
		"  ret 0\n"
		"}\n";
	static const char own[] =
		"object $__zomp_abi_v1 size 4 align 4 global {\n"
		"  bytes 05 00 00 00\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = globaladdr $__zomp_abi_v1\n"
		"  store.i8 [v1+1], 2 align 1\n"
		"  v2 = load.i8 [v1+0] align 1\n"
		"  v3 = load.i8 [v1+1] align 1\n"
		"  v4 = zext.i32.i8 v2\n"
		"  v5 = zext.i32.i8 v3\n"
		"  v6 = mul.i32 v4, 10\n"
		"  v7 = add.i32 v6, v5\n"
		"  ret v7\n"
		"}\n";

	/* The module starts and runs. */
	expect_code("abi mark", 4, refer, 7);

	/*
	 * The object is one byte of 0, and its address is what the pointer
	 * object holds: (0 + 1) * 5.
	 */
	expect_code("abi mark read", 4, read_it, 5);

	/* It is read-only, and one byte long. */
	expect_end("abi mark store", 4, 0, store_it, IR_INTERP_TRAP, "store to read-only");
	expect_end("abi mark past the end", 4, 0, past_it, IR_INTERP_TRAP, "load out of bounds");

	/* Any other object without an image still cannot be run. */
	expect_refused("other undefined object", other, "undefined object");

	/* An object the program defines under the name is the program's own (writable, 4 bytes): 5 * 10 + 2. */
	expect_code("defined abi mark", 4, own, 52);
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

	/* The worksharing, synchronization and omp_* entries the interpreter runs. */
	test_worksharing();
	test_single_and_nothing();
	test_levels();
	test_settings();
	test_clock();
	test_locks();
	test_types_and_mark();
	test_abi_mark();

	/* The tool. */
	test_ccrun();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_interp_omp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
