/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the small Forth of the boot loader's command line
 * (bootloader/common/ok-forth.c and bootloader/common/ok-forth-run.c),
 * linked as they are built.
 *
 * It has four parts:
 *
 * - a table of typed lines and the whole output they must give, each run
 *   one step at a time, many steps at a time and with the output taken one
 *   byte at a time;
 * - the loader's commands: what text they are given inside and outside a
 *   definition, and what a refused command leaves behind;
 * - the limits and odd cases;
 * - many random lines, after each of which the interpreter must still be
 *   able to add one and two.
 *
 * Expected values are worked out by hand from the rules of the interpreter,
 * not taken from what the code answers.
 *
 * tests/ok-forth-host-test.sh builds and runs it.  The last line is "PASS"
 * or "FAIL".
 */

#include "bootloader/common/ok-forth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of what one case writes. */
#define CAPTURE_ROOM 65536U

/* The number of random lines. */
#define RANDOM_LINES 200000UL

/* The most steps a random line runs before it is stopped. */
#define RANDOM_STEPS 20000U

/* The most lines one case of the table types. */
#define CASE_LINES 8

/* The most failures that are printed. */
#define FAILURES_PRINTED 40

/* The ways a case is run. */
enum way {
	WAY_ONE_STEP = 0,
	WAY_MANY_STEPS,
	WAY_ONE_BYTE,
	WAY_COUNT
};

/* What the test does with a command the interpreter asks for. */
enum refusal {
	REFUSE_NOTHING = 0,
	REFUSE_WITH_MESSAGE,
	REFUSE_QUIETLY
};

/* One case of the table: the typed lines and all that they write. */
struct test_case {
	const char *lines[CASE_LINES];
	const char *expected;
};

/* The loader's commands of the test. */
static const struct zbl_ok_command commands[] = {
	{ "boot", 1 },
	{ "menu", 0 }
};

/* The interpreter under test. */
static struct zbl_ok_forth forth;

/* What the interpreter wrote and what was noted of the commands. */
static char captured[CAPTURE_ROOM];
static size_t captured_length;

/* What is done with a command. */
static enum refusal refusal;

/* How many checks ran and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The built-in words, all of which a listing must give. */
static const char *const builtin_words[] = {
	"dup", "?dup", "drop", "swap", "over", "rot", "nip", "tuck", "2dup", "2drop", "depth", "clear",
	"+", "-", "*", "/", "mod", "/mod", "negate", "abs", "min", "max", "1+", "1-",
	"and", "or", "xor", "invert", "lshift", "rshift",
	"=", "<>", "<", ">", "<=", ">=", "u<", "0=", "0<", "true", "false",
	".", "u.", ".d", ".h", ".s", "cr", "space", "emit", "type", "hex", "decimal", "evaluate", "eval",
	">r", "r>", "r@", "i", "j", "leave", "unloop", "exit", "abort",
	":", ";", "constant", "value", "to", "recurse", "if", "else", "then",
	"do", "?do", "loop", "+loop", "begin", "until", "again", "while", "repeat",
	"\"", ".\"", "d#", "h#", "\\", "("
};

/* The table of the cases; numbers are read and written in base 16 until a case says decimal. */
static const struct test_case cases[] = {
	/* The examples of the command line. */
	{ { ": stars 0 do 2a emit loop cr ;", "5 stars" }, "*****\n" },
	{ { ": twice", "dup +", ";", "8 twice ." }, "10 " },
	{ { "foo 1 2", ".s" }, "foo ?\nEmpty " },
	{ { "1 +" }, "Stack Underflow\n" },
	{ { ": hello .\" Hello, zedBSD\" cr ;", "hello" }, "Hello, zedBSD\n" },

	/* The unknown word, also where a number or a value is wanted. */
	{ { "foo" }, "foo ?\n" },
	{ { "d# zz" }, "zz ?\n" },
	{ { "h# -" }, "- ?\n" },
	{ { "to dup" }, "dup ?\n" },
	{ { "1 constant c", "2 to c" }, "c ?\n" },
	{ { "to nowhere" }, "nowhere ?\n" },
	{ { "aaaaaaaaaabbbbbbbbbbccccccccccdddddddddd" }, "aaaaaaaaaabbbbbbbbbbccccccccccd... ?\n" },
	{ { "x\x80y" }, "x?y ?\n" },
	{ { "10000000000000000 ." }, "10000000000000000 ?\n" },

	/* The stacks. */
	{ { "drop" }, "Stack Underflow\n" },
	{ { "1 swap" }, "Stack Underflow\n" },
	{ { "constant x" }, "Stack Underflow\n" },
	{ { "value x" }, "Stack Underflow\n" },
	{ { "to x" }, "x ?\n" },
	{ { "1 value x", "to x" }, "Stack Underflow\n" },
	{ { ": f 41 0 do 1 loop ;", "f" }, "Stack Overflow\n" },
	{ { ": f 3f 0 do 1 loop depth . ;", "f" }, "3f " },
	{ { ": f 40 0 do 1 loop depth . ;", "f" }, "Stack Overflow\n" },
	{ { ": f r> ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f r@ ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f unloop ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f leave ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f i . ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f 1 0 do j loop ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f 1 0 do unloop loop ;", "f" }, "Return Stack Underflow\n" },
	{ { ": g i ;", ": f 1 0 do g loop ;", "f" }, "Return Stack Underflow\n" },
	{ { ": f recurse ;", "f" }, "Return Stack Overflow\n" },
	{ { ": f 41 0 do 1 >r loop ;", "f" }, "Return Stack Overflow\n" },

	/* Division by zero. */
	{ { "1 0 /" }, "Divide by zero\n" },
	{ { "1 0 mod" }, "Divide by zero\n" },
	{ { "1 0 /mod" }, "Divide by zero\n" },

	/* The ranges of type and evaluate. */
	{ { "0 -1 type" }, "Bad string\n" },
	{ { "-1 1 type" }, "Bad string\n" },
	{ { "1000 1 type" }, "Bad string\n" },
	{ { "fff 2 type" }, "Bad string\n" },
	{ { "0 1001 type" }, "Bad string\n" },
	{ { "0 -1 evaluate" }, "Bad string\n" },
	{ { "1001 0 evaluate" }, "Bad string\n" },

	/* Strings that are not closed. */
	{ { "\" abc" }, "Unfinished string\n" },
	{ { ".\" abc" }, "Unfinished string\n" },
	{ { ".\"" }, "Unfinished string\n" },
	{ { ": f \" abc ;" }, "Unfinished string\n" },

	/* Too deep: the fifth evaluate and the thirty-third open word. */
	{ { ": f \" f\" evaluate ;", "f" }, "Too deep\n" },
	{ { ": f if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if" }, "Too deep\n" },
	{ { ": f 0 if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if if then then then then then then then then then then then then then then then then then then then then then then then then then then then then then then then then ;", "f .s" }, "Empty " },

	/* The words that only a definition has. */
	{ { "exit" }, "exit is only for a definition\n" },
	{ { "recurse" }, "recurse is only for a definition\n" },
	{ { "i" }, "i is only for a definition\n" },
	{ { "j" }, "j is only for a definition\n" },
	{ { "leave" }, "leave is only for a definition\n" },
	{ { "unloop" }, "unloop is only for a definition\n" },
	{ { "1 >r" }, ">r is only for a definition\n" },
	{ { "r>" }, "r> is only for a definition\n" },
	{ { "r@" }, "r@ is only for a definition\n" },
	{ { ";" }, "; is only for a definition\n" },
	{ { "EXIT" }, "EXIT is only for a definition\n" },

	/* The words that cannot be used in a definition. */
	{ { ": f :" }, ": cannot be used in a definition\n" },
	{ { ": f constant" }, "constant cannot be used in a definition\n" },
	{ { ": f value" }, "value cannot be used in a definition\n" },
	{ { "1 if constant x then" }, "constant cannot be used in a definition\n" },

	/* Flow words that do not fit. */
	{ { "then" }, "then does not fit here\n" },
	{ { "else" }, "else does not fit here\n" },
	{ { "loop" }, "loop does not fit here\n" },
	{ { "+loop" }, "+loop does not fit here\n" },
	{ { "until" }, "until does not fit here\n" },
	{ { "again" }, "again does not fit here\n" },
	{ { "while" }, "while does not fit here\n" },
	{ { "repeat" }, "repeat does not fit here\n" },
	{ { ": f do until" }, "until does not fit here\n" },
	{ { ": f if ;" }, "; does not fit here\n" },
	{ { "1 if ;" }, "; does not fit here\n" },
	{ { "1 if recurse" }, "recurse does not fit here\n" },
	{ { ": f else" }, "else does not fit here\n" },
	{ { ": f begin then" }, "then does not fit here\n" },
	{ { ": f begin while until" }, "until does not fit here\n" },
	{ { ": f begin repeat" }, "repeat does not fit here\n" },
	{ { ": f if else else" }, "else does not fit here\n" },

	/* Names that cannot be made. */
	{ { ": dup ;" }, "dup is built in\n" },
	{ { ": BOOT ;" }, "BOOT is built in\n" },
	{ { "0 constant menu" }, "menu is built in\n" },
	{ { "0 value if" }, "if is built in\n" },
	{ { ": ; ;" }, "; is built in\n" },
	{ { ":" }, "A name is missing\n" },
	{ { "0 constant" }, "A name is missing\n" },
	{ { "0 value" }, "A name is missing\n" },
	{ { "to" }, "A name is missing\n" },
	{ { "d#" }, "A name is missing\n" },
	{ { "h#" }, "A name is missing\n" },
	{ { ": abcdefghijklmnopqrstuvwxyz012345 ;" }, "The name is too long\n" },
	{ { "1 constant abcdefghijklmnopqrstuvwxyz012345" }, "The name is too long\n" },
	{ { ": abcdefghijklmnopqrstuvwxyz01234 1 . ;", "abcdefghijklmnopqrstuvwxyz01234" }, "1 " },
	{ { ": a 1 ;", ": b a ;", ": a 2 ;", "b . a ." }, "a isn't unique\n1 2 " },
	{ { ": hello 1 . ;", ": hello hello 2 . ;", "hello" }, "hello isn't unique\n1 2 " },

	/* The stack words. */
	{ { "1 dup . ." }, "1 1 " },
	{ { "1 2 drop ." }, "1 " },
	{ { "1 2 swap . ." }, "1 2 " },
	{ { "1 2 over . . ." }, "1 2 1 " },
	{ { "1 2 3 rot . . ." }, "1 3 2 " },
	{ { "1 2 3 rot .s" }, "2 3 1 " },
	{ { "1 2 nip .s" }, "2 " },
	{ { "1 2 tuck .s" }, "2 1 2 " },
	{ { "1 2 2dup .s" }, "1 2 1 2 " },
	{ { "1 2 3 2drop .s" }, "1 " },
	{ { "0 ?dup .s" }, "0 " },
	{ { "5 ?dup .s" }, "5 5 " },
	{ { "depth . 1 2 depth ." }, "0 2 " },
	{ { "1 2 clear .s" }, "Empty " },
	{ { "1 2", "+ ." }, "3 " },

	/* Arithmetic. */
	{ { "2 3 + ." }, "5 " },
	{ { "a 3 - ." }, "7 " },
	{ { "3 a - ." }, "-7 " },
	{ { "6 7 * ." }, "2a " },
	{ { "decimal 6 7 * ." }, "42 " },
	{ { "7fffffffffffffff 1 + ." }, "-8000000000000000 " },
	{ { "-8000000000000000 1 - ." }, "7fffffffffffffff " },
	{ { "ffffffffffffffff . ffffffffffffffff u." }, "-1 ffffffffffffffff " },
	{ { "decimal 7 2 / . 7 2 mod . 7 2 /mod . ." }, "3 1 3 1 " },
	{ { "decimal -7 2 / . -7 2 mod . -7 2 /mod . ." }, "-4 1 -4 1 " },
	{ { "decimal 7 -2 / . 7 -2 mod . 7 -2 /mod . ." }, "-4 -1 -4 -1 " },
	{ { "decimal -7 -2 / . -7 -2 mod . -7 -2 /mod . ." }, "3 -1 3 -1 " },
	{ { "decimal 6 -3 / . 6 -3 mod ." }, "-2 0 " },
	{ { "decimal -9223372036854775808 -1 / ." }, "-9223372036854775808 " },
	{ { "decimal -9223372036854775808 -1 mod ." }, "0 " },
	{ { "decimal -9223372036854775808 -1 /mod . ." }, "-9223372036854775808 0 " },
	{ { "5 negate . -8000000000000000 negate ." }, "-5 -8000000000000000 " },
	{ { "-5 abs . 5 abs ." }, "5 5 " },
	{ { "3 -4 min . 3 -4 max ." }, "-4 3 " },
	{ { "f 1+ . 10 1- ." }, "10 f " },
	{ { "ffffffffffffffff 1+ . 0 1- ." }, "0 -1 " },
	{ { "c a and . c a or . c a xor ." }, "8 e 6 " },
	{ { "0 invert . 5 invert ." }, "-1 -6 " },
	{ { "1 0 lshift . decimal 1 63 lshift u." }, "1 9223372036854775808 " },
	{ { "decimal 1 64 lshift . 1 -1 lshift ." }, "0 0 " },
	{ { "decimal -1 0 rshift u. -1 63 rshift ." }, "18446744073709551615 1 " },
	{ { "decimal -1 64 rshift . -1 -1 rshift ." }, "0 0 " },

	/* Comparisons. */
	{ { "1 1 = . 1 2 = ." }, "-1 0 " },
	{ { "1 1 <> . 1 2 <> ." }, "0 -1 " },
	{ { "-1 1 < . 1 -1 < ." }, "-1 0 " },
	{ { "-1 1 > . 1 -1 > ." }, "0 -1 " },
	{ { "1 1 <= . 2 1 <= ." }, "-1 0 " },
	{ { "1 1 >= . 1 2 >= ." }, "-1 0 " },
	{ { "-1 1 u< . 1 -1 u< ." }, "0 -1 " },
	{ { "0 0= . 5 0= ." }, "-1 0 " },
	{ { "-1 0< . 0 0< ." }, "-1 0 " },
	{ { "true . false ." }, "-1 0 " },

	/* Writing. */
	{ { "decimal 255 .h" }, "ff " },
	{ { "ff .d -1 .d" }, "255 -1 " },
	{ { "decimal -255 .h" }, "-ff " },
	{ { ".s 1 -2 .s" }, "Empty 1 -2 " },
	{ { "cr space cr" }, "\n \n" },
	{ { "41 emit 80 41 + emit" }, "AA" },
	{ { "7 emit a emit" }, "?\n" },
	{ { "\" hello\" type" }, "hello" },
	{ { "\" \" type .s" }, "Empty " },
	{ { "\" a b\" type" }, "a b" },
	{ { "\"  x\" type" }, " x" },
	{ { "\" abc\" . ." }, "3 0 " },
	{ { ".\" abc\"" }, "abc" },
	{ { ".\" \"" }, "" },
	{ { "10 . decimal 10 ." }, "10 10 " },
	{ { "hex 10 decimal ." }, "16 " },
	{ { "d# 10 ." }, "a " },
	{ { "decimal h# ff ." }, "255 " },
	{ { ": h hex ;", "decimal h 10 ." }, "10 " },
	{ { ": d decimal ;", "10 d ." }, "16 " },
	{ { ": n d# 16 h# 16 ;", "decimal n . ." }, "22 16 " },

	/* Evaluate. */
	{ { "\" 1 2 + .\" evaluate" }, "3 " },
	{ { "\" 1 2 + .\" eval" }, "3 " },
	{ { "\" 1\" evaluate 2 . ." }, "2 1 " },
	{ { ": f \" 1 .\" evaluate 2 . ;", "f" }, "1 2 " },
	{ { "0 0 evaluate .s" }, "Empty " },
	{ { ": g \" : h\" evaluate 1 . ;", "g 2 . ;", "h" }, "1 2 " },

	/* The return stack. */
	{ { ": f >r r@ . r> . ;", "7 f" }, "7 7 " },
	{ { ": f 3 0 do i . loop ;", "f" }, "0 1 2 " },
	{ { ": g 2 0 do 2 0 do j . i . loop loop ;", "g" }, "0 0 0 1 1 0 1 1 " },
	{ { ": f 1 >r exit ;", ": g f .\" ok\" ;", "g" }, "ok" },

	/* Loops. */
	{ { ": f ?do i . loop .\" e\" ;", "3 3 f 5 3 f" }, "e3 4 e" },
	{ { ": f a 0 do i . 3 +loop ;", "f" }, "0 3 6 9 " },
	{ { ": f 0 3 do i . -1 +loop ;", "f" }, "3 2 1 0 " },
	{ { "0 3 do i . -1 +loop" }, "3 2 1 0 " },
	{ { ": f 6 0 do i . 3 +loop ;", "f" }, "0 3 " },
	{ { ": f 0 5 do i . -2 +loop ;", "f" }, "5 3 1 " },
	{ { ": f a 0 do i . i 2 = if leave then loop .\" x\" ;", "f" }, "0 1 2 x" },
	{ { ": f a 0 do i 3 = if unloop exit then i . loop ;", "f" }, "0 1 2 " },
	{ { ": f 5 0 do exit loop ;", ": g f .\" ok\" ;", "g" }, "ok" },
	{ { ": f 3 begin dup . 1- dup 0= until drop ;", "f" }, "3 2 1 " },
	{ { ": f 0 begin dup 3 < while dup . 1+ repeat drop ;", "f" }, "0 1 2 " },
	{ { ": f 0 begin 1+ dup . dup 3 = if drop exit then again ;", "f" }, "1 2 3 " },
	{ { ": f if .\" y\" else .\" n\" then ;", "1 f 0 f -1 f" }, "yny" },

	/* Flow words outside a definition. */
	{ { "1 if 2 . then" }, "2 " },
	{ { "0 if 2 . else 3 . then" }, "3 " },
	{ { "3 0 do i . loop" }, "0 1 2 " },
	{ { "3 3 ?do i . loop .s" }, "Empty " },
	{ { "0 begin 1+ dup 3 = until ." }, "3 " },
	{ { "0 begin dup 2 < while dup . 1+ repeat drop" }, "0 1 " },
	{ { "1 if", "2 .", "then" }, "2 " },
	{ { "1 if exit then 5 ." }, "5 " },
	{ { "1 if 2 . then 1 if 3 . then 4 ." }, "2 3 4 " },
	{ { "1 if 2 . then : a 7 . ;", "a" }, "2 7 " },
	{ { "2 0 do 2 0 do j . loop loop" }, "0 0 1 1 " },

	/* Constants, values and recurse. */
	{ { "5 constant c c ." }, "5 " },
	{ { "1 value v v . 2 to v v ." }, "1 2 " },
	{ { "1 value v", ": s to v ;", "9 s v ." }, "9 " },
	{ { "5 constant c", ": f c 1+ . ;", "f" }, "6 " },
	{ { ": fact dup 1 > if dup 1- recurse * then ;", "5 fact ." }, "78 " },

	/* Abort, comments and names. */
	{ { "1 2 abort 3 .", ".s" }, "Empty " },
	{ { "1 . abort" }, "1 " },
	{ { "1 . \\ 2 ." }, "1 " },
	{ { "1 ( 2 . ) 3 ." }, "3 " },
	{ { "1 . ( abc", "2 ." }, "1 2 " },
	{ { ": f ( a b ) + ;", "1 2 f ." }, "3 " },
	{ { ": Ab 1 . ;", "aB AB" }, "1 1 " },
	{ { "1 DUP . ." }, "1 1 " },
	{ { ": add 1+ . ;", "add" }, "Stack Underflow\n" },

	/* What an error leaves. */
	{ { "1 . foo" }, "1 \nfoo ?\n" },
	{ { "cr foo" }, "\nfoo ?\n" },
	{ { "decimal foo", "10 ." }, "foo ?\n10 " },
	{ { ": zz 1 foo", "zz" }, "foo ?\nzz ?\n" },
	{ { "1 foo 2 .", ".s" }, "foo ?\nEmpty " },
	{ { "1 constant k", "foo", "k ." }, "foo ?\n1 " }
};

static void check(int condition, const char *what);
static void capture_bytes(const char *bytes, size_t length);
static void capture_clear(void);
static void take_command(void);
static int feed_bytes(const char *line, size_t length, enum way way);
static int feed(const char *line, enum way way);
static void start(void);
static int invariants_hold(void);
static void table_run(unsigned long *lines);
static void expect_output(const char *const *lines, const char *expected, const char *what);
static void commands_run(void);
static void refusals_run(void);
static void names_run(void);
static void limits_run(void);
static void rollback_run(void);
static void stop_run(void);
static void full_run(void);
static void null_run(void);
static unsigned long random_next(void);
static void random_token(char *token, size_t capacity);
static void random_line(char *line, size_t capacity);
static void random_run(void);

int
main(void)
{
	unsigned long lines;

	/* Runs the table and the dedicated parts. */
	lines = 0;
	table_run(&lines);
	printf("(a) %lu typed lines in %lu cases, each run three ways\n", lines, (unsigned long)(sizeof(cases) / sizeof(cases[0])));
	commands_run();
	refusals_run();
	names_run();
	limits_run();
	rollback_run();
	stop_run();
	full_run();
	null_run();

	/* Runs the random lines. */
	random_run();
	printf("(d) %lu random lines\n", RANDOM_LINES);

	/* Reports the result on the last line. */
	printf("%lu checks, %lu failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("PASS\n");
	return 0;
}

/* Counts a check and prints it when it failed. */
static void
check(
	int condition,
	const char *what)
{
	checks++;

	/* Prints the failure, the first ones only. */
	if (!condition) {
		failures++;
		if (failures <= FAILURES_PRINTED)
			printf("FAIL: %s\n", what);
	}
}

/* Appends bytes to what was written. */
static void
capture_bytes(
	const char *bytes,
	size_t length)
{
	/* Drops what does not fit. */
	if (length > CAPTURE_ROOM - 1 - captured_length)
		length = CAPTURE_ROOM - 1 - captured_length;
	memcpy(captured + captured_length, bytes, length);
	captured_length += length;
	captured[captured_length] = '\0';
}

/* Forgets what was written. */
static void
capture_clear(void)
{
	captured_length = 0;
	captured[0] = '\0';
}

/* Notes a command as <name:argument> and refuses it if the test says so. */
static void
take_command(void)
{
	struct zbl_ok_text argument;
	unsigned command;

	command = zbl_ok_forth_command(&forth, &argument);
	capture_bytes("<", 1);
	capture_bytes(commands[command].name, strlen(commands[command].name));
	capture_bytes(":", 1);
	capture_bytes(argument.bytes, argument.length);
	capture_bytes(">", 1);

	/* Refuses the command. */
	if (refusal == REFUSE_WITH_MESSAGE)
		zbl_ok_forth_refuse(&forth, "no disk");
	else if (refusal == REFUSE_QUIETLY)
		zbl_ok_forth_refuse(&forth, NULL);
}

/* Gives one line and runs it until the interpreter is ready; returns 0 when it never is. */
static int
feed_bytes(
	const char *line,
	size_t length,
	enum way way)
{
	struct zbl_ok_text text;
	enum zbl_ok_state state;
	unsigned long rounds;
	unsigned steps;
	size_t taken;

	zbl_ok_forth_line(&forth, line, length);
	steps = 4096;
	if (way == WAY_ONE_STEP)
		steps = 1;

	/* Does what the interpreter asks until it is ready. */
	for (rounds = 0; rounds < 1000000UL; rounds++) {
		state = zbl_ok_forth_step(&forth, steps);
		if (state == ZBL_OK_READY)
			return 1;
		if (state == ZBL_OK_OUTPUT) {
			text = zbl_ok_forth_output(&forth);
			check(text.length > 0 && text.length <= ZBL_OK_OUT_MAX, "output length");
			taken = text.length;
			if (way == WAY_ONE_BYTE)
				taken = 1;
			capture_bytes(text.bytes, taken);
			zbl_ok_forth_taken(&forth, taken);
		} else if (state == ZBL_OK_COMMAND) {
			take_command();
		}
	}

	/* The line never ended. */
	return 0;
}

/* Gives one line of text. */
static int
feed(
	const char *line,
	enum way way)
{
	int ready;

	ready = feed_bytes(line, strlen(line), way);
	return ready;
}

/* Empties the interpreter and what was written. */
static void
start(void)
{
	zbl_ok_forth_init(&forth, commands, sizeof(commands) / sizeof(commands[0]));
	capture_clear();
	refusal = REFUSE_NOTHING;
}

/* Tells whether every count of the interpreter is inside its room. */
static int
invariants_hold(void)
{
	/* Checks each count against its limit. */
	if (forth.depth > ZBL_OK_STACK_MAX || forth.return_depth > ZBL_OK_RETURN_MAX)
		return 0;
	if (forth.code_used > ZBL_OK_CODE_MAX || forth.code_kept > forth.code_used)
		return 0;
	if (forth.text_used > ZBL_OK_TEXT_MAX || forth.text_kept > forth.text_used)
		return 0;
	if (forth.word_count > ZBL_OK_WORD_MAX || forth.source_depth > ZBL_OK_SOURCE_MAX)
		return 0;
	if (forth.control_depth > ZBL_OK_CONTROL_MAX || forth.out_length > ZBL_OK_OUT_MAX)
		return 0;

	/* Succeeded: all are inside. */
	return 1;
}

/* Runs every case of the table each way. */
static void
table_run(
	unsigned long *lines)
{
	static const char *const way_names[WAY_COUNT] = { "one step", "many steps", "one byte" };
	char what[512];
	size_t index;
	int line;
	int ready;
	enum way way;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		for (line = 0; line < CASE_LINES && cases[index].lines[line] != NULL; line++)
			(*lines)++;

		for (way = WAY_ONE_STEP; way < WAY_COUNT; way++) {
			start();
			ready = 1;
			for (line = 0; line < CASE_LINES && cases[index].lines[line] != NULL; line++) {
				if (!feed(cases[index].lines[line], way))
					ready = 0;
			}

			snprintf(what, sizeof(what), "case %lu (%s) %s: got [%s] want [%s]", (unsigned long)index, cases[index].lines[0],
				 way_names[way], captured, cases[index].expected);
			check(ready && strcmp(captured, cases[index].expected) == 0, what);
			check(invariants_hold(), "invariants of a case");
		}
	}
}

/* Runs some lines each way and compares all they write. */
static void
expect_output(
	const char *const *lines,
	const char *expected,
	const char *what)
{
	char message[512];
	enum refusal chosen;
	enum way way;
	int line;

	/* The refusal is set by the caller; start() resets it. */
	chosen = refusal;
	for (way = WAY_ONE_STEP; way < WAY_COUNT; way++) {
		start();
		refusal = chosen;
		for (line = 0; lines[line] != NULL; line++)
			check(feed(lines[line], way), "a line ends");
		snprintf(message, sizeof(message), "%s (way %d): got [%s] want [%s]", what, (int)way, captured, expected);
		check(strcmp(captured, expected) == 0, message);
		check(invariants_hold(), "invariants of an output");
	}
	refusal = REFUSE_NOTHING;
}

/* Checks what text the commands are given. */
static void
commands_run(void)
{
	static const char *const outside[] = { "boot  disk0:3 vmunix.old  ", NULL };
	static const char *const alone[] = { "boot", NULL };
	static const char *const no_line[] = { "5 menu 6 . .", NULL };
	static const char *const no_line_word[] = { "menu x", NULL };
	static const char *const upper[] = { "BOOT a", NULL };
	static const char *const defined[] = { ": old boot disk0:3 vmunix.old ;", "old", NULL };
	static const char *const to_end[] = { ": a boot x", ";", "a", NULL };
	static const char *const semicolon[] = { ": a boot x ; y", NULL };
	static const char *const glued[] = { ": a boot x;y ;", "a", NULL };
	static const char *const evaluated[] = { "\" boot a b\" evaluate 1 .", NULL };
	static const char *const temporary[] = { "1 if boot q", "then", NULL };
	static const char *const temporary_semicolon[] = { "1 if boot q ; then", NULL };
	static const char *const order[] = { ".\" a\" menu .\" b\"", NULL };
	static const char *const menu_in_word[] = { ": m menu 1 . ;", "m m", NULL };
	static const char *const stack_around[] = { "1 menu 2", ".s", NULL };
	static const char *const redefined_boot[] = { ": go boot a ;", ": go2 go go ;", "go2", NULL };

	refusal = REFUSE_NOTHING;
	expect_output(outside, "<boot:disk0:3 vmunix.old>", "a command takes the rest of the line");
	expect_output(alone, "<boot:>", "a command with no text");
	expect_output(no_line, "<menu:>6 5 ", "a command that takes no line");
	expect_output(no_line_word, "<menu:>x ?\n", "a word after a command that takes no line");
	expect_output(upper, "<boot:a>", "a command in capitals");
	expect_output(defined, "<boot:disk0:3 vmunix.old>", "a command in a definition");
	expect_output(to_end, "<boot:x>", "a command up to the end of a line of a definition");
	expect_output(semicolon, "y ?\n", "a command up to the semicolon");
	expect_output(glued, "<boot:x;y>", "a semicolon inside a word");
	expect_output(evaluated, "<boot:a b>1 ", "a command inside evaluate");
	expect_output(temporary, "<boot:q>", "a command in a temporary definition");
	expect_output(temporary_semicolon, "; does not fit here\n", "a semicolon after a command of a temporary definition");
	expect_output(order, "a<menu:>b", "output and command in order");
	expect_output(menu_in_word, "<menu:>1 <menu:>1 ", "a command inside a word");
	expect_output(stack_around, "<menu:>1 2 ", "the stack stays around a command");
	expect_output(redefined_boot, "<boot:a><boot:a>", "a word of words with commands");
}

/* Checks what a refused command leaves behind. */
static void
refusals_run(void)
{
	static const char *const message[] = { "1 2 boot x", ".s", NULL };
	static const char *const after_output[] = { ".\" x\" boot y", NULL };
	static const char *const rest[] = { "menu 1 .", NULL };
	static const char *const inside[] = { ": a menu 1 . ;", "a 2 .", ".s", NULL };
	static const char *const word_after[] = { ": a 1 . ;", "menu", "a", NULL };
	struct zbl_ok_text argument;
	char long_message[128];
	enum zbl_ok_state state;
	unsigned command;

	refusal = REFUSE_WITH_MESSAGE;
	expect_output(message, "<boot:x>no disk\nEmpty ", "a refused command empties the stack");
	refusal = REFUSE_WITH_MESSAGE;
	expect_output(after_output, "x<boot:y>\nno disk\n", "the message starts a new line");
	refusal = REFUSE_WITH_MESSAGE;
	expect_output(rest, "<menu:>no disk\n", "the rest of the line is dropped");
	refusal = REFUSE_WITH_MESSAGE;
	expect_output(inside, "<menu:>no disk\nEmpty ", "the rest of a word is dropped");
	refusal = REFUSE_WITH_MESSAGE;
	expect_output(word_after, "<menu:>no disk\n1 ", "the words stay after a refusal");
	refusal = REFUSE_QUIETLY;
	expect_output(message, "<boot:x>Empty ", "a quiet refusal writes nothing");
	refusal = REFUSE_QUIETLY;
	expect_output(rest, "<menu:>", "a quiet refusal drops the rest");

	/* A long message is cut at 64 bytes. */
	start();
	memset(long_message, 'm', sizeof(long_message));
	long_message[100] = '\0';
	zbl_ok_forth_line(&forth, "menu", 4);
	state = zbl_ok_forth_step(&forth, 100);
	check(state == ZBL_OK_COMMAND, "a command is asked for");
	command = zbl_ok_forth_command(&forth, &argument);
	check(command == 1 && argument.length == 0, "the command and its empty text");
	zbl_ok_forth_refuse(&forth, long_message);
	state = zbl_ok_forth_step(&forth, 100);
	check(state == ZBL_OK_OUTPUT, "a message is shown");
	argument = zbl_ok_forth_output(&forth);
	check(argument.length == 65 && argument.bytes[63] == 'm' && argument.bytes[64] == '\n', "a long message is cut");
	zbl_ok_forth_taken(&forth, 1000);
	state = zbl_ok_forth_step(&forth, 100);
	check(state == ZBL_OK_READY, "ready after a message");
}

/* Checks the listing of all words. */
static void
names_run(void)
{
	const char *name;
	unsigned index;
	unsigned count;
	size_t builtin;
	int found;
	char what[128];

	/* The words made by the person come from the newest, then the built-in ones, then the commands. */
	start();
	check(feed(": a ;", WAY_MANY_STEPS), "define a");
	check(feed("1 constant b", WAY_MANY_STEPS), "define b");
	name = zbl_ok_forth_name(&forth, 0);
	check(name != NULL && strcmp(name, "b") == 0, "the newest word first");
	name = zbl_ok_forth_name(&forth, 1);
	check(name != NULL && strcmp(name, "a") == 0, "then the older one");

	count = 0;
	while (zbl_ok_forth_name(&forth, count) != NULL)
		count++;
	check(count == 2 + sizeof(builtin_words) / sizeof(builtin_words[0]) + 2, "the number of all words");
	name = zbl_ok_forth_name(&forth, count - 2);
	check(name != NULL && strcmp(name, "boot") == 0, "the first command");
	name = zbl_ok_forth_name(&forth, count - 1);
	check(name != NULL && strcmp(name, "menu") == 0, "the last command");

	/* Every built-in word is listed. */
	for (builtin = 0; builtin < sizeof(builtin_words) / sizeof(builtin_words[0]); builtin++) {
		found = 0;
		for (index = 0; index < count; index++) {
			name = zbl_ok_forth_name(&forth, index);
			if (strcmp(name, builtin_words[builtin]) == 0)
				found++;
		}
		snprintf(what, sizeof(what), "%s is listed once", builtin_words[builtin]);
		check(found == 1, what);
	}

	/* A word being made is not listed. */
	start();
	check(feed(": half 1", WAY_MANY_STEPS), "open a definition");
	name = zbl_ok_forth_name(&forth, 0);
	check(name != NULL && strcmp(name, "half") != 0, "an open definition is not listed");
}

/* Checks the lengths of lines, the loops that never end and the prompt's state. */
static void
limits_run(void)
{
	static const char *const overflow[] = { "begin 1 again", NULL };
	static const char *const recursion[] = { ": f recurse ;", "f", NULL };
	char line[400];
	enum zbl_ok_state state;
	int ready;
	int round;

	expect_output(overflow, "Stack Overflow\n", "a loop that pushes");
	expect_output(recursion, "Return Stack Overflow\n", "a word that calls itself");

	/* An empty line and a line of blanks are ready at once. */
	start();
	zbl_ok_forth_line(&forth, "", 0);
	state = zbl_ok_forth_step(&forth, 4096);
	check(state == ZBL_OK_READY, "an empty line");
	zbl_ok_forth_line(&forth, "   \t  ", 6);
	state = zbl_ok_forth_step(&forth, 4096);
	check(state == ZBL_OK_READY, "a blank line");
	state = zbl_ok_forth_step(&forth, 4096);
	check(state == ZBL_OK_READY, "ready again");
	check(captured_length == 0, "nothing written");

	/* A line of 255 bytes is read whole. */
	start();
	memset(line, ' ', sizeof(line));
	memcpy(line + 252, "1 .", 3);
	ready = feed_bytes(line, 255, WAY_MANY_STEPS);
	check(ready && strcmp(captured, "1 ") == 0, "255 bytes");

	/* A longer one is cut after 255 bytes, so the last period is not read. */
	start();
	memset(line, ' ', sizeof(line));
	memcpy(line + 249, "1 . 2 .", 7);
	ready = feed_bytes(line, 300, WAY_MANY_STEPS);
	check(ready && strcmp(captured, "1 ") == 0, "300 bytes are cut");
	capture_clear();
	check(feed(".s", WAY_MANY_STEPS) && strcmp(captured, "2 ") == 0, "the number before the cut stays");

	/* The prompt changes while a definition is open. */
	start();
	check(zbl_ok_forth_compiling(&forth) == 0, "not compiling at first");
	check(feed(": twice", WAY_MANY_STEPS), "open");
	check(zbl_ok_forth_compiling(&forth) == 1, "compiling after a colon");
	check(feed(";", WAY_MANY_STEPS), "close");
	check(zbl_ok_forth_compiling(&forth) == 0, "not compiling after a semicolon");
	check(feed("1 if", WAY_MANY_STEPS), "open a temporary one");
	check(zbl_ok_forth_compiling(&forth) == 1, "compiling after if");
	check(feed("then", WAY_MANY_STEPS), "close it");
	check(zbl_ok_forth_compiling(&forth) == 0, "not compiling after then");

	/* A loop that never ends keeps running. */
	start();
	zbl_ok_forth_line(&forth, "begin again", 11);
	for (round = 0; round < 100; round++) {
		state = zbl_ok_forth_step(&forth, 4096);
		check(state == ZBL_OK_RUNNING, "still running");
	}
	zbl_ok_forth_stop(&forth);
	ready = feed_bytes("", 0, WAY_MANY_STEPS);
	check(ready && strcmp(captured, "Stopped.\n") == 0, "stopped");
	check(forth.depth == 0 && zbl_ok_forth_compiling(&forth) == 0, "stopped leaves nothing");

	/* A temporary definition gives its room back when the line ends. */
	start();
	for (round = 0; round < 10000; round++) {
		capture_clear();
		ready = feed("1 if 2 . then", WAY_MANY_STEPS);
		if (!ready || strcmp(captured, "2 ") != 0)
			break;
	}
	check(round == 10000, "10000 temporary definitions");
	check(forth.code_used == forth.code_kept && forth.code_kept == 0, "no code is kept");
}

/* Checks that a definition that fails gives back all it took. */
static void
rollback_run(void)
{
	uint32_t code;
	uint32_t text;
	int round;
	int ready;

	start();
	check(feed(": a .\" kept\" 1 ;", WAY_MANY_STEPS), "a first word");
	code = forth.code_kept;
	text = forth.text_kept;
	for (round = 0; round < 1000; round++) {
		capture_clear();
		ready = feed(": g 1 2 3 4 5 6 .\" abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz\" foo", WAY_MANY_STEPS);
		if (!ready || strcmp(captured, "foo ?\n") != 0)
			break;
	}
	check(round == 1000, "1000 failing definitions");
	check(forth.code_used == code && forth.text_used == text, "nothing taken");
	capture_clear();
	check(feed(": b a . ;", WAY_MANY_STEPS) && feed("b", WAY_MANY_STEPS), "define afterwards");
	check(strcmp(captured, "kept1 ") == 0, "the old word still works");
}

/* Checks that stopping during a long output drops it and still says so. */
static void
stop_run(void)
{
	char expected[2048];
	struct zbl_ok_text text;
	enum zbl_ok_state state;
	size_t length;
	int count;
	int ready;

	/* 64 of the smallest number in decimal are 64 times 21 bytes. */
	start();
	check(feed(": f 40 0 do -8000000000000000 loop ;", WAY_MANY_STEPS), "a filler");
	check(feed("f decimal", WAY_MANY_STEPS), "fill the stack");
	expected[0] = '\0';
	for (count = 0; count < 64; count++)
		strcat(expected, "-9223372036854775808 ");
	ready = feed(".s", WAY_MANY_STEPS);
	check(ready && strcmp(captured, expected) == 0, "a long stack");
	capture_clear();
	ready = feed(".s", WAY_ONE_BYTE);
	check(ready && strcmp(captured, expected) == 0, "a long stack one byte at a time");

	/* Stops while only part of it was shown. */
	capture_clear();
	zbl_ok_forth_line(&forth, ".s", 2);
	state = zbl_ok_forth_step(&forth, 1);
	check(state == ZBL_OK_OUTPUT, "a part of the stack");
	text = zbl_ok_forth_output(&forth);
	length = text.length;
	check(length > 150, "a full part");
	zbl_ok_forth_taken(&forth, 3);
	zbl_ok_forth_stop(&forth);
	ready = feed_bytes("", 0, WAY_MANY_STEPS);
	check(ready && captured_length >= 9 && strcmp(captured + captured_length - 9, "Stopped.\n") == 0, "stopped during output");
	check(captured_length <= ZBL_OK_OUT_MAX, "the rest is dropped");
	check(invariants_hold(), "invariants after stop");

	/* The same with the buffer not taken at all. */
	start();
	check(feed(": f 40 0 do -8000000000000000 loop ;", WAY_MANY_STEPS), "a filler");
	zbl_ok_forth_line(&forth, "f decimal .s", 12);
	state = zbl_ok_forth_step(&forth, 4096);
	check(state == ZBL_OK_OUTPUT, "output before stop");
	zbl_ok_forth_stop(&forth);
	zbl_ok_forth_stop(&forth);
	ready = feed_bytes("", 0, WAY_MANY_STEPS);
	check(ready && captured_length <= ZBL_OK_OUT_MAX, "two stops fit");
	check(captured_length >= 9 && strcmp(captured + captured_length - 9, "Stopped.\n") == 0, "the last message is whole");
}

/* Checks each part of the dictionary when it is full. */
static void
full_run(void)
{
	char line[260];
	char definition[300];
	char name[16];
	int round;
	int ready;

	/* The 129th word does not fit. */
	start();
	for (round = 0; round < 128; round++) {
		snprintf(line, sizeof(line), "d# %d constant w%d", round, round);
		ready = feed(line, WAY_MANY_STEPS);
		if (!ready)
			break;
	}
	check(round == 128 && captured_length == 0, "128 words");
	check(feed("0 constant over", WAY_MANY_STEPS), "one more");
	check(strcmp(captured, "Dictionary full\n") == 0, "words are full");
	capture_clear();
	check(feed(": over ;", WAY_MANY_STEPS) && strcmp(captured, "Dictionary full\n") == 0, "words are full for a colon");
	capture_clear();
	check(feed("w127 . w0 .", WAY_MANY_STEPS) && strcmp(captured, "7f 0 ") == 0, "the words stay");

	/* The text storage holds 4096 bytes: 20 strings of 200 bytes and then not a 21st. */
	start();
	memset(line, 0, sizeof(line));
	strcpy(line, ".\" ");
	memset(line + 3, 'x', 200);
	line[203] = '"';
	for (round = 0; round < 30; round++) {
		snprintf(name, sizeof(name), "t%d", round);
		snprintf(definition, sizeof(definition), ": %s %s ;", name, line);
		capture_clear();
		ready = feed(definition, WAY_MANY_STEPS);
		if (!ready || captured_length != 0)
			break;
	}
	check(round == 20, "20 long strings fit");
	check(strcmp(captured, "Dictionary full\n") == 0, "text is full");
	check(forth.text_used == 4000, "the failed one took nothing");

	/* Code is 2048 cells: each word here takes 1 cell for its end and 2 for each number. */
	start();
	strcpy(line, ": c");
	for (round = 0; round < 100; round++)
		strcat(line, " 7");
	strcat(line, " ;");
	for (round = 0; round < 30; round++) {
		capture_clear();
		ready = feed(line, WAY_MANY_STEPS);
		if (!ready)
			break;
		if (strstr(captured, "Dictionary full") != NULL)
			break;
	}
	check(round == 10, "10 words of 201 cells fit");
	check(forth.code_used == 2010, "code of the failed one is given back");
}

/* Checks calls without the interpreter. */
static void
null_run(void)
{
	struct zbl_ok_text text;
	struct zbl_ok_text argument;
	enum zbl_ok_state state;
	unsigned command;
	const char *name;
	int compiling;

	zbl_ok_forth_init(NULL, commands, 2);
	zbl_ok_forth_line(NULL, "1", 1);
	state = zbl_ok_forth_step(NULL, 1);
	check(state == ZBL_OK_READY, "step without an interpreter");
	text = zbl_ok_forth_output(NULL);
	check(text.length == 0, "output without an interpreter");
	zbl_ok_forth_taken(NULL, 1);
	command = zbl_ok_forth_command(NULL, &argument);
	check(command == 0 && argument.length == 0, "command without an interpreter");
	zbl_ok_forth_refuse(NULL, "x");
	zbl_ok_forth_stop(NULL);
	compiling = zbl_ok_forth_compiling(NULL);
	check(compiling == 0, "compiling without an interpreter");
	name = zbl_ok_forth_name(NULL, 0);
	check(name == NULL, "name without an interpreter");
}

/* The next number of a fixed sequence. */
static unsigned long
random_next(void)
{
	static unsigned long long state = 0x2545f4914f6cdd1dULL;

	state = state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (unsigned long)(state >> 33);
}

/* Picks one token: a word, a number, a name, a command, a string or odd bytes. */
static void
random_token(
	char *token,
	size_t capacity)
{
	static const char *const numbers[] = { "0", "3", "-1", "4", "7fffffffffffffff", "-8000000000000000", "ffffffffffffffff", "40", "-" };
	static const char *const names[] = { "a", "b", "c", "x", "foo", "A", "abcdefghijklmnopqrstuvwxyzabcdefgh" };
	static const char *const strings[] = { "\" 3 4 + .\"", "\" abc\"", ".\" q\"", "\" : z\"", "\" begin\"", "\"", "\" x\" evaluate", "( y )" };
	static const char odd[] = "03456789abcdefxyz:;\"\\().+-*<>=?#\x80\x01";
	unsigned long choice;
	size_t length;
	size_t index;

	choice = random_next() % 100;
	if (choice < 58) {
		snprintf(token, capacity, "%s", builtin_words[random_next() % (sizeof(builtin_words) / sizeof(builtin_words[0]))]);
	} else if (choice < 74) {
		snprintf(token, capacity, "%s", numbers[random_next() % (sizeof(numbers) / sizeof(numbers[0]))]);
	} else if (choice < 84) {
		snprintf(token, capacity, "%s", names[random_next() % (sizeof(names) / sizeof(names[0]))]);
	} else if (choice < 87) {
		snprintf(token, capacity, "%s", commands[random_next() % 2].name);
	} else if (choice < 94) {
		snprintf(token, capacity, "%s", strings[random_next() % (sizeof(strings) / sizeof(strings[0]))]);
	} else {
		length = 1 + random_next() % 6;
		if (length >= capacity)
			length = capacity - 1;
		for (index = 0; index < length; index++)
			token[index] = odd[random_next() % (sizeof(odd) - 1)];
		token[length] = '\0';
	}
}

/* Makes one random line, now and then longer than a line may be. */
static void
random_line(
	char *line,
	size_t capacity)
{
	char token[64];
	size_t length;
	unsigned count;
	unsigned index;

	length = 0;
	line[0] = '\0';
	count = 1 + (unsigned)(random_next() % 16);
	if (random_next() % 50 == 0)
		count = 100;

	for (index = 0; index < count; index++) {
		random_token(token, sizeof(token));
		if (length + strlen(token) + 2 >= capacity)
			break;
		if (index != 0)
			line[length++] = ' ';
		strcpy(line + length, token);
		length += strlen(token);
	}
}

/* Runs many random lines and checks after each that the interpreter still works. */
static void
random_run(void)
{
	char line[600];
	struct zbl_ok_text text;
	enum zbl_ok_state state;
	unsigned long number;
	unsigned long total;
	unsigned long rounds;
	unsigned budget;
	size_t taken;
	int ready;

	start();
	for (number = 0; number < RANDOM_LINES; number++) {
		if (number % 100 == 0)
			start();
		capture_clear();
		random_line(line, sizeof(line));
		zbl_ok_forth_line(&forth, line, strlen(line));

		/* Runs at most the budget of steps, taking the output in parts. */
		total = 0;
		ready = 0;
		for (rounds = 0; rounds < 100000UL; rounds++) {
			budget = 1 + (unsigned)(random_next() % 500);
			state = zbl_ok_forth_step(&forth, budget);
			total += budget;
			if (state == ZBL_OK_READY) {
				ready = 1;
				break;
			}
			if (state == ZBL_OK_OUTPUT) {
				text = zbl_ok_forth_output(&forth);
				taken = 1 + random_next() % text.length;
				zbl_ok_forth_taken(&forth, taken);
			} else if (state == ZBL_OK_COMMAND) {
				if (random_next() % 4 == 0)
					zbl_ok_forth_refuse(&forth, "refused");
			}
			if (total > RANDOM_STEPS) {
				zbl_ok_forth_stop(&forth);
				ready = feed_bytes("", 0, WAY_MANY_STEPS);
				break;
			}
		}
		check(ready, line);
		check(invariants_hold(), "invariants after a random line");

		/* Closes an open definition, then adds one and two. */
		if (zbl_ok_forth_compiling(&forth)) {
			zbl_ok_forth_stop(&forth);
			check(feed_bytes("", 0, WAY_MANY_STEPS), "stop an open definition");
		}
		capture_clear();
		ready = feed("clear decimal 1 2 + .", WAY_MANY_STEPS);
		check(ready && strcmp(captured, "3 ") == 0, line);
		check(forth.code_used == forth.code_kept && forth.text_used == forth.text_kept, "nothing left over");

		if (failures > FAILURES_PRINTED)
			break;
	}
}
