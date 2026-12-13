/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Noreturn and <stdnoreturn.h>.
 *
 * Clauses: 6.7.4, 7.23, 7.13.
 *
 * A function declared _Noreturn never returns to its caller, so the only way
 * to observe one without ending the program is a function that leaves with
 * longjmp.  Each such function below ends in a jump, the test that called it
 * through setjmp lands again with the value the jump sent, and a call that came
 * back instead would be counted as a failure.
 */

#include <setjmp.h>
#include <stdnoreturn.h>

#include "c17check.h"

/* The environment every jump of this program returns to. */
static jmp_buf jump_target;

/* Counts how many noreturn functions returned to their caller, which none may do. */
static volatile int jump_returns;

/* A noreturn function declared first, so that the later definition repeats the specifier. */
static _Noreturn void jump_declared(int value);

/*
 * The function specifier written in each place a declaration allows it.
 *
 * Values referenced: [C17] 6.7.4p1 (the function specifier is one of the
 * declaration specifiers, which 6.7p1 lets come in any order) and 7.23p1 (the
 * macro noreturn expands to _Noreturn).
 */
static _Noreturn void jump_first(int value);
static void _Noreturn jump_after_type(int value);
static noreturn void jump_by_macro(int value);
static _Noreturn int jump_with_result(int value);
static inline _Noreturn void jump_inline(int value);
extern _Noreturn void jump_external(int value);

/* Jumps with the value it is given, after an ordinary call that returns. */
static _Noreturn void jump_chain(int value);

/* Adapts the noreturn function that has an int result to the common signature. */
static void jump_with_result_adapter(int value);

/* Divides, or jumps when the denominator is zero, to show a noreturn call on one branch only. */
static int guarded_divide(int numerator, int denominator);

/* Calls a function that ends in a jump and reports the value the setjmp it came back to returned. */
static int jump_through(void (*jumper)(int), int sent);

/* Calls a division that jumps on one of its paths and reports how it ended. */
static int divide_through(int numerator, int denominator);

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks that a noreturn function leaves through the jump with the value it sends. */
static void check_jump_values(void);

/* Checks the declarations: each placement of the specifier, repetition, and the macro of the header. */
static void check_declarations(void);

/* Checks that a noreturn function is called through a pointer and does not change the function type. */
static void check_function_type(void);

/* Checks a call to a noreturn function on one path of a function that also returns. */
static void check_conditional_jump(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_jump_values();
	check_declarations();
	check_function_type();
	check_conditional_jump();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 4);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-4-noreturn");

	/* Ends with the status of the checks. */
	return status;
}

/* A noreturn function declared first, so that the later definition repeats the specifier. */
static _Noreturn void
jump_declared(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Leaves through the jump with the value it is given. */
static _Noreturn void
jump_first(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Leaves through the jump; the specifier follows the type. */
static void _Noreturn
jump_after_type(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Leaves through the jump; the specifier is the macro of the header stdnoreturn.h. */
static noreturn void
jump_by_macro(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Leaves through the jump; the function has a result type other than void. */
static _Noreturn int
jump_with_result(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Leaves through the jump; the function is also an inline function. */
static inline _Noreturn void
jump_inline(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Leaves through the jump; the function has external linkage. */
_Noreturn void
jump_external(
	int value)
{
	/* Leaves through the jump, as a noreturn function must. */
	longjmp(jump_target, value);
}

/* Jumps with the value it is given, after an ordinary call that returns. */
static _Noreturn void
jump_chain(
	int value)
{
	/* Leaves through another noreturn function. */
	jump_first(value);
}

/* Adapts the noreturn function that has an int result to the common signature. */
static void
jump_with_result_adapter(
	int value)
{
	/* Calls the function that never returns. */
	jump_with_result(value);
}

/* Divides, or jumps when the denominator is zero, to show a noreturn call on one branch only. */
static int
guarded_divide(
	int numerator,
	int denominator)
{
	/* Leaves through the jump with the value 7 when the division is impossible. */
	if (denominator == 0) {
		jump_first(7);
	}

	/* Divides, as an ordinary function does on the path that has no jump. */
	return numerator / denominator;
}

/* Calls a function that ends in a jump and reports the value the setjmp it came back to returned. */
static int
jump_through(
	void (*jumper)(int),
	int sent)
{
	/*
	 * Runs the function that must not return.  7.13.1.1p4: the setjmp macro is
	 * the whole controlling expression of the switch statement.
	 */
	switch (setjmp(jump_target)) {
	case 0:
		jumper(sent);
		jump_returns++;
		return -1;
	case 1:
		return 1;
	case 2:
		return 2;
	case 3:
		return 3;
	case 4:
		return 4;
	case 5:
		return 5;
	case 7:
		return 7;
	case 9:
		return 9;
	default:
		return 99;
	}
}

/* Calls a division that jumps on one of its paths and reports how it ended. */
static int
divide_through(
	int numerator,
	int denominator)
{
	int quotient;

	/*
	 * Runs the division.  7.13.1.1p4: the setjmp macro is one operand of an
	 * equality operator whose other operand is a constant, and the comparison
	 * is the whole controlling expression of the statement.
	 */
	if (setjmp(jump_target) == 0) {
		quotient = guarded_divide(numerator, denominator);
		return quotient;
	}

	/* The jump brought control back: the result tells the division did not finish. */
	return -100;
}

/* Checks that a noreturn function leaves through the jump with the value it sends. */
static void
check_jump_values(void)
{
	int landed;

	/* 6.7.4p8: a function declared _Noreturn does not return to its caller, so the jump is the only exit. */
	jump_returns = 0;
	landed = jump_through(jump_first, 5);
	C17_CHECK(landed == 5);
	landed = jump_through(jump_first, 3);
	C17_CHECK(landed == 3);

	/* 7.13.2.1p4: the jump cannot make setjmp return 0, so a value of 0 comes back as 1. */
	landed = jump_through(jump_first, 0);
	C17_CHECK(landed == 1);

	/* 6.7.4p8: a noreturn function that calls another one leaves through that one. */
	landed = jump_through(jump_chain, 4);
	C17_CHECK(landed == 4);

	/* 6.7.4p8: none of the calls above came back to its caller. */
	C17_CHECK(jump_returns == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the declarations: each placement of the specifier, repetition, and the macro of the header. */
static void
check_declarations(void)
{
	int landed;

	/* 6.7.4p1: the specifier before the type, after the type, written by the header macro, or with a result. */
	jump_returns = 0;
	landed = jump_through(jump_declared, 9);
	C17_CHECK(landed == 9);
	landed = jump_through(jump_after_type, 2);
	C17_CHECK(landed == 2);
	landed = jump_through(jump_by_macro, 3);
	C17_CHECK(landed == 3);
	landed = jump_through(jump_with_result_adapter, 4);
	C17_CHECK(landed == 4);

	/* 6.7.4p6 and p7: an inline function and a function with external linkage may be noreturn. */
	landed = jump_through(jump_inline, 5);
	C17_CHECK(landed == 5);
	landed = jump_through(jump_external, 7);
	C17_CHECK(landed == 7);

	/* 6.7.4p8: none of the calls above came back to its caller. */
	C17_CHECK(jump_returns == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks that a noreturn function is called through a pointer and does not change the function type. */
static void
check_function_type(void)
{
	void (*pointer)(int);
	int landed;

	/* 6.7.4p1: the specifier is no part of the function type, so a plain pointer type can hold the function. */
	pointer = jump_first;
	landed = jump_through(pointer, 2);
	C17_CHECK(landed == 2);

	/* 6.7.4p1: the type of the noreturn function is the same as that of an ordinary function of the same shape. */
	C17_CHECK(_Generic(jump_first, void (*)(int): 1, default: 0) == 1);
	C17_CHECK(_Generic(jump_by_macro, void (*)(int): 1, default: 0) == 1);
	C17_CHECK(_Generic(jump_with_result, int (*)(int): 1, default: 0) == 1);

	/* 7.23p1: the macro noreturn expands to the keyword, so it can be tested as a macro name. */
#ifdef noreturn
	C17_CHECK(1);
#else
	C17_CHECK(0);
#endif

	/* 6.7.4p8: none of the calls came back to its caller. */
	C17_CHECK(jump_returns == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks a call to a noreturn function on one path of a function that also returns. */
static void
check_conditional_jump(void)
{
	int quotient;

	/* 6.7.4p8: a noreturn call on one branch leaves the other branch to return as usual: 20 / 4 = 5. */
	quotient = divide_through(20, 4);
	C17_CHECK(quotient == 5);

	/* 6.7.4p8: the branch that calls the noreturn function leaves through the jump, so the call did not return. */
	quotient = divide_through(20, 0);
	C17_CHECK(quotient == -100);

	/* 6.7.4p8: the path that returns is still usable after a jump left the other one. */
	quotient = divide_through(9, 3);
	C17_CHECK(quotient == 3);

	/* Records that this group of checks ran. */
	groups_run++;
}
