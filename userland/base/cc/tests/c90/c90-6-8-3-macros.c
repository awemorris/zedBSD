/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: macro replacement.
 *
 * Clauses: 6.8.3.
 *
 * The macros are checked by the values of the expressions they expand to,
 * and the text of a stringized argument by comparing the characters.  The
 * exact token sequences of the examples of 6.8.3.5 are not compared here.
 */

#include "c90check.h"

/* Objects and functions that macros of the same name wrap, which show that a macro is not expanded in its own replacement. */
static int counter = 10;
static int selected = 6;
static int AA = 6;
static int identity(int value);

/* Turns the argument into a string literal. */
#define str(s) # s

/* Expands the argument, then turns the result into a string literal. */
#define xstr(s) str(s)

/* Joins the two arguments into one token. */
#define cat(a, b) a ## b

/* Expands the arguments, then joins them. */
#define xcat(a, b) cat(a, b)

/* A macro with no replacement list, which expands to nothing. */
#define EMPTY

/* An object-like macro with a number. */
#define NUMBER 7

/* An object-like macro with an expression that depends on operator precedence in the use. */
#define SUM_BARE 1 + 2
#define SUM_PARENTHESIZED (1 + 2)

/* A function-like macro whose parameter is used without parentheses, so a complex argument changes the meaning. */
#define DOUBLE_BARE(a) a * 2

/* A function-like macro whose parameter is used in parentheses. */
#define DOUBLE_SAFE(a) ((a) * 2)

/* A function-like macro with two parameters. */
#define ADD(a, b) ((a) + (b))

/* A function-like macro that uses another macro in its replacement list. */
#define ADD_THEN_DOUBLE(a, b) DOUBLE_SAFE(ADD(a, b))

/* A function-like macro with a parameter used twice. */
#define SQUARE(a) ((a) * (a))

/* A macro that takes no arguments, and so is used with an empty parenthesized list. */
#define NO_ARGUMENTS() 42

/* A macro that expands to another macro name, which is then expanded in the rescanning. */
#define INDIRECT NUMBER

/* A macro named like an object, whose replacement list uses the object, which is not expanded again. */
#define counter (counter + 1)

/* A macro named like a function, whose replacement list calls the function, which is not expanded again. */
#define identity(a) (identity(a) + 100)

/* Two macros that refer to each other, ending in the name of an object, which is not expanded again. */
#define AA BB
#define BB AA

/* A macro whose name is a function, defined in parentheses to avoid the macro, as the library functions do. */
#define length(a) (sizeof(a) / sizeof((a)[0]))

/* A macro redefined with an identical replacement list, which is allowed. */
#define REDEFINED 5
#define REDEFINED 5

/* A macro redefined with different spacing inside but the same tokens, which is the same replacement list. */
#define SPACED(a) ( a   +   1 )
#define SPACED(a) ( a + 1 )

/* A macro defined with a list that holds a comma inside parentheses. */
#define FIRST_OF(pair) first_of_pair pair

/* Takes the two values of a pair given in parentheses and returns the first. */
static int first_of_pair(int first, int second);

/* A function whose name is also a macro, defined with its name in parentheses. */
static int (length)(int value);

/* Reports whether two NUL-terminated texts hold the same characters. */
static int same_text(const char *left, const char *right);

/* Checks the macros whose replacement is an object-like or function-like text. */
static void check_expansion(void);

/* Checks that the arguments are expanded first and the replacement then rescanned. */
static void check_arguments_and_rescan(void);

/* Checks the stringizing operator. */
static void check_stringize(void);

/* Checks the token pasting operator. */
static void check_paste(void);

/* Checks that a macro is not expanded again inside its own replacement. */
static void check_no_recursion(void);

/* Checks the macros with calls that span lines, names without arguments, and redefinition. */
static void check_forms(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_expansion();
	check_arguments_and_rescan();
	check_stringize();
	check_paste();
	check_no_recursion();
	check_forms();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-8-3-macros");

	/* Ends with the status of the checks. */
	return status;
}

/* Reports whether two NUL-terminated texts hold the same characters. */
static int
same_text(
	const char *left,
	const char *right)
{
	/* Walks both texts while the characters agree. */
	while (*left != '\0' && *left == *right) {
		left++;
		right++;
	}

	/* Reports a mismatch when one text ended before the other. */
	if (*left != *right)
		return 0;

	/* Succeeded: the texts are equal. */
	return 1;
}

/* Returns its argument. */
static int
(identity)(
	int value)
{
	/* Reports the argument. */
	return value;
}

/* Takes the two values of a pair given in parentheses and returns the first. */
static int
first_of_pair(
	int first,
	int second)
{
	/* Reports the first of the two arguments. */
	return first + 0 * second;
}

/* A function whose name is also a macro, defined with its name in parentheses. */
static int
(length)(
	int value)
{
	/* Reports the argument plus one. */
	return value + 1;
}

/* Checks the macros whose replacement is an object-like or function-like text. */
static void
check_expansion(void)
{
	int value;

	/* Stores an object-like macro in an object. */
	value = NUMBER;

	/* 6.8.3: an object-like macro is replaced by its replacement list wherever the name appears as a token. */
	C90_CHECK(NUMBER == 7);
	C90_CHECK(value == 7);
	C90_CHECK(NUMBER + NUMBER == 14);
	C90_CHECK(INDIRECT == 7);

	/* 6.8.3: a macro with an empty replacement list vanishes from the text. */
	C90_CHECK(1 EMPTY + EMPTY 2 == 3);
	C90_CHECK(NO_ARGUMENTS() == 42);

	/* 6.8.3: the replacement list is not parenthesized for the user, so the surrounding operators change the meaning. */
	C90_CHECK(SUM_BARE * 2 == 5);
	C90_CHECK(SUM_PARENTHESIZED * 2 == 6);

	/* 6.8.3: a function-like macro replaces its parameters with the arguments, tokens as written. */
	C90_CHECK(DOUBLE_BARE(1 + 1) == 3);
	C90_CHECK(DOUBLE_SAFE(1 + 1) == 4);
	C90_CHECK(DOUBLE_BARE(3) == 6);
	C90_CHECK(ADD(2, 3) == 5);
	C90_CHECK(ADD(2 * 3, 4) == 10);
	C90_CHECK(SQUARE(3) == 9);
	C90_CHECK(SQUARE(1 + 2) == 9);
}

/* Checks that the arguments are expanded first and the replacement then rescanned. */
static void
check_arguments_and_rescan(void)
{
	/* 6.8.3.1: each argument is completely macro-replaced before it is substituted for the parameter. */
	C90_CHECK(ADD(NUMBER, NUMBER) == 14);
	C90_CHECK(DOUBLE_SAFE(NUMBER) == 14);
	C90_CHECK(DOUBLE_SAFE(ADD(1, 2)) == 6);

	/* 6.8.3.4: the replacement list is rescanned, so macros in it are replaced too, with the macro's arguments. */
	C90_CHECK(ADD_THEN_DOUBLE(2, 3) == 10);
	C90_CHECK(ADD_THEN_DOUBLE(NUMBER, ADD(1, 2)) == 20);

	/* 6.8.3: an argument may hold parentheses, and commas inside the parentheses do not separate arguments. */
	C90_CHECK(FIRST_OF((6, 7)) == 6);
	C90_CHECK(DOUBLE_SAFE((1, 2)) == 4);
	C90_CHECK(ADD((1, 2), (3, 4)) == 6);

	/* 6.8.3: an argument that is a string with a parenthesis or a comma in it is not split. */
	C90_CHECK(same_text(str(")"), "\")\""));
	C90_CHECK(same_text(str(","), "\",\""));
}

/* Checks the stringizing operator. */
static void
check_stringize(void)
{
	/* 6.8.3.2: the stringizing operator makes a string literal from the spelling of the argument tokens. */
	C90_CHECK(same_text(str(abc), "abc"));
	C90_CHECK(same_text(str(a + b), "a + b"));
	C90_CHECK(same_text(str(1.5), "1.5"));
	C90_CHECK(same_text(str(x=y), "x=y"));

	/* 6.8.3.2: white space between the tokens of the argument becomes one space, and at the ends it is removed. */
	C90_CHECK(same_text(str(  a    +    b  ), "a + b"));
	C90_CHECK(same_text(str(a+b), "a+b"));
	C90_CHECK(same_text(str(a /* comment */ + b), "a + b"));

	/* 6.8.3.2: a backslash is added before each double quote and each backslash in a string or character constant. */
	C90_CHECK(same_text(str("hello"), "\"hello\""));
	C90_CHECK(same_text(str("a\nb"), "\"a\\nb\""));
	C90_CHECK(same_text(str('a'), "'a'"));
	C90_CHECK(same_text(str('"'), "'\"'"));
	C90_CHECK(same_text(str('\\'), "'\\\\'"));
	C90_CHECK(same_text(str("\\"), "\"\\\\\""));

	/* 6.8.3.2: the argument is not macro-replaced first, but is when another macro passes it on. */
	C90_CHECK(same_text(str(NUMBER), "NUMBER"));
	C90_CHECK(same_text(xstr(NUMBER), "7"));
	C90_CHECK(same_text(xstr(SUM_BARE), "1 + 2"));
	C90_CHECK(same_text(xstr(ADD(1, 2)), "((1) + (2))"));
	C90_CHECK(same_text(str(ADD(1, 2)), "ADD(1, 2)"));
}

/* Checks the token pasting operator. */
static void
check_paste(void)
{
	int ab;
	int a1;
	int xy;
	int count;

	/* Gives the objects whose names the pasting makes. */
	ab = 11;
	a1 = 22;
	xy = 33;
	count = 4;

	/* 6.8.3.3: the operator joins the last token of the left side and the first token of the right into one token. */
	C90_CHECK(cat(a, b) == 11);
	C90_CHECK(cat(a, 1) == 22);
	C90_CHECK(cat(x, y) == 33);
	C90_CHECK(cat(1, 2) == 12);
	C90_CHECK(cat(1, 2) + cat(3, 4) == 12 + 34);

	/* 6.8.3.3: the joined token is a valid token such as an operator or a number made of two parts. */
	C90_CHECK(cat(1, .5) == 1.5);
	C90_CHECK(cat(0, x10) == 16);
	count cat(+, +);
	C90_CHECK(count == 5);
	count cat(<<, =) 2;
	C90_CHECK(count == 20);
	count cat(-, =) 5;
	C90_CHECK(count == 15);

	/* 6.8.3.3: the arguments of the operator are not expanded first, so a macro name is joined as written. */
	C90_CHECK(same_text(str(cat(NUMBER, 1)), "cat(NUMBER, 1)"));
	C90_CHECK(xcat(NUMBER, 1) == 71);
	C90_CHECK(xcat(1, NUMBER) == 17);

	/* 6.8.3.3: the result of the joining is rescanned, so it is expanded when it names a macro. */
	C90_CHECK(cat(NUM, BER) == 7);
	C90_CHECK(cat(SUM_, BARE) * 2 == 5);
}

/* Checks that a macro is not expanded again inside its own replacement. */
static void
check_no_recursion(void)
{
	int result;

	/* 6.8.3.4: a macro name in its own replacement list is left as it is, so it refers to the object of that name. */
	C90_CHECK(counter == 11);
	C90_CHECK(counter + counter == 22);

	/* 6.8.3.4: the same holds for a function-like macro whose replacement calls the function of the same name. */
	result = identity(5);
	C90_CHECK(result == 105);
	C90_CHECK(identity(identity(1)) == 1 + 100 + 100);
	C90_CHECK((identity)(5) == 5);

	/* 6.8.3.4: two macros that expand to each other stop when the first name comes back, which then names an object. */
	C90_CHECK(AA == 6);

	/* 6.8.3.4: a function defined with its name in parentheses is not affected by a macro of that name. */
	C90_CHECK((length)(4) == 5);
	C90_CHECK(selected == 6);
}

/* Checks the macros with calls that span lines, names without arguments, and redefinition. */
static void
check_forms(void)
{
	int total;
	int array[5];

	/* Gives the array a size the length macro measures. */
	array[0] = 0;
	total = 0;

	/* 6.8.3: the arguments of a macro call may be spread over several lines, and white space between tokens does not matter. */
	total = ADD(
		1,
		2
	);
	C90_CHECK(total == 3);
	total = ADD  (  4  ,  5  );
	C90_CHECK(total == 9);

	/* 6.8.3: a function-like macro name used without a parenthesis after it is not a call, and a macro may measure an array. */
	C90_CHECK(length(array) == 5);
	C90_CHECK(length("abc") == 4);

	/* 6.8.3: a macro defined twice with the same replacement list is allowed and keeps its meaning. */
	C90_CHECK(REDEFINED == 5);
	C90_CHECK(SPACED(2) == 3);
	C90_CHECK(SPACED(2) * 2 == 6);

	/* 6.8.3: a macro removed with undef is no longer replaced, and may then be defined with another value. */
#define TEMPORARY 1
	total = TEMPORARY;
#undef TEMPORARY
#define TEMPORARY 2
	total = total * 10 + TEMPORARY;
#undef TEMPORARY
	C90_CHECK(total == 12);
}
