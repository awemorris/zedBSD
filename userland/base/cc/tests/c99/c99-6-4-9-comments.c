/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: // comments.
 *
 * Clauses: 6.4.9.
 *
 * Translation phase 2 splices lines before comments are recognized, so a
 * line comment whose last character is a backslash continues on the next
 * line.  Phase 3 replaces every comment by one space character.
 */

#include "c99check.h"

/* The macro whose replacement list ends with a line comment. */
#define TWELVE 12 // the comment is not part of the replacement list

/* Checks the end of a line comment and the code around it. */
static void check_line_comment(void);

/* Checks the comment forms that hide or reveal the other comment form. */
static void check_nested_forms(void);

/* Checks the comments that lie inside literals, and the one that needs the splice. */
static void check_literals_and_splice(void);

/* Checks that a comment separates the tokens around it. */
static void check_separation(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_line_comment();
	check_nested_forms();
	check_literals_and_splice();
	check_separation();

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-4-9-comments");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the end of a line comment and the code around it. */
static void
check_line_comment(void)
{
	int value;

	/* 6.4.9: the code before the characters // is kept, the rest of the line is dropped. */
	value = 1; // value = 2;
	C99_CHECK(value == 1);

	// 6.4.9: the comment ends before the new-line, so the next line is code.
	value = 3;
	C99_CHECK(value == 3);

	/* 6.4.9: a line comment may hold characters that would start other tokens. */
	value = 4; // " ' */ a lone ` and a lone @ and the start of a string "
	C99_CHECK(value == 4);

	/* 6.4.9: an empty line comment is a comment. */
	value = 5; //
	C99_CHECK(value == 5);

	/* 6.4.9: a line comment ends a preprocessing directive without being part of it. */
	C99_CHECK(TWELVE == 12);
	C99_CHECK(TWELVE + 1 == 13);
}

/* Checks the comment forms that hide or reveal the other comment form. */
static void
check_nested_forms(void)
{
	int value;

	/* 6.4.9: the characters // inside a block comment do not start a line comment. */
	value = 5; /* // */ value = 6;
	C99_CHECK(value == 6);

	/* 6.4.9: a block comment holding // runs on until its own end. */
	value = 7;
	/* // this line is inside the block comment
	   value = 99;
	   // and so is this one */
	C99_CHECK(value == 7);

	/* 6.4.9: the characters slash and star inside a line comment do not start a block comment. */
	value = 8; // /* not the start of a block comment
	C99_CHECK(value == 8);
	value = 9;
	C99_CHECK(value == 9);

	/* 6.4.9: two slashes followed by a star start a line comment, so the division below is not made. */
	value = 8 //* comment */ 2
	;
	C99_CHECK(value == 8);

	/* 6.4.9: a line comment may follow a block comment on the same line. */
	value = 10; /* first */ // second
	C99_CHECK(value == 10);
}

/* Checks the comments that lie inside literals, and the one that needs the splice. */
static void
check_literals_and_splice(void)
{
	const char *slashes;
	int value;

	/* 6.4.9: the characters // inside a string literal are characters of the string. */
	slashes = "//";
	C99_CHECK(slashes[0] == '/');
	C99_CHECK(slashes[1] == '/');
	C99_CHECK(slashes[2] == '\0');
	C99_CHECK(sizeof("a // b") == 7);

	/* 6.4.9: the characters slash and star inside a string literal are characters of the string. */
	C99_CHECK(sizeof("/* */") == 6);

	/* 6.4.9: a character constant holding a slash does not start a comment. */
	C99_CHECK('/' == 0x2f);
	value = '/' + '/'; // two slashes in character constants
	C99_CHECK(value == 0x5e);

	/*
	 * 5.1.1.2 phase 2 and 6.4.9: a backslash at the end of a line comment splices the next line into
	 * the comment, so the assignment on the next line does not happen.
	 */
	value = 11;
	// the comment goes on to the next line \
	value = 12;
	C99_CHECK(value == 11);
	value = 13;
	C99_CHECK(value == 13);
}

/* Checks that a comment separates the tokens around it. */
static void
check_separation(void)
{
	int value;

	/* 5.1.1.2 phase 3: a block comment becomes one space, so the two minus signs stay two tokens. */
	value = 2 -/* between */-1;
	C99_CHECK(value == 3);

	/* 5.1.1.2 phase 3: a line comment becomes one space as well. */
	value = 2 - // before the second minus
		-1;
	C99_CHECK(value == 3);

	/* 5.1.1.2 phase 3: an empty block comment between two plus signs keeps two operators. */
	value = 5 +/**/+ 1;
	C99_CHECK(value == 6);

	/* 5.1.1.2 phase 3: a line comment may sit between the parts of an expression. */
	value = 1 + // the first part is 1
		2 + // the second part is 2
		4;      // the third part is 4
	C99_CHECK(value == 7);
}
