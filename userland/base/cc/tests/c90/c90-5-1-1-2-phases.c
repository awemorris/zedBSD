/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the translation phases and trigraph sequences.
 *
 * Clauses: 5.1.1.2, 5.2.1.1.
 */

#include "c90check.h"

/* A macro defined by a directive whose first character is a trigraph for the number sign. */
??=define TRIGRAPH_DIRECTIVE 7

/* A macro defined by a directive whose name is split by a backslash and a newline. */
#def\
ine SPLICED_DIRECTIVE 11

/* A macro whose replacement list contains a comment, which is one space. */
#define COMMENT_BETWEEN(a, b) a/* separates */b

/* Turns the tokens of the argument into the text of a string literal. */
#define TEXT(tokens) #tokens

/* Expands the argument first, then turns its tokens into the text of a string literal. */
#define EXPANDED_TEXT(tokens) TEXT(tokens)

/* An array written with the trigraphs for the brackets and the braces. */
static int bracketed??(3??) = ??< 5, 6, 7 ??>;

/* Reports whether two NUL-terminated texts hold the same characters. */
static int same_text(const char *left, const char *right);

/* Checks that trigraph sequences are replaced in the first phase. */
static void check_trigraphs(void);

/* Checks that a backslash and a newline join two lines in the second phase. */
static void check_splicing(void);

/* Checks that a comment is replaced by one space in the third phase. */
static void check_comments(void);

/* Checks that escape sequences are decoded before adjacent strings are joined. */
static void check_strings(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_trigraphs();
	check_splicing();
	check_comments();
	check_strings();

	/* Reports the checks of this program. */
	status = c90_finish("c90-5-1-1-2-phases");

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

/* Checks that trigraph sequences are replaced in the first phase. */
static void
check_trigraphs(void)
{
	int tri??/
gr = 6;
	int block_ran;
	char text[4];

	/* Starts the values the replaced characters are compared with. */
	block_ran = 0;
	text[0] = '?';
	text[1] = '?';
	text[2] = '?';
	text[3] = '\0';

	/* 5.2.1.1: the trigraph for the number sign starts a preprocessing directive. */
	C90_CHECK(TRIGRAPH_DIRECTIVE == 7);

	/* 5.2.1.1: the trigraphs for the brackets and braces build an array. */
	C90_CHECK(bracketed??(1??) == 6);
	C90_CHECK(sizeof bracketed == 3 * sizeof bracketed[0]);

	/* 5.2.1.1: the trigraph for the backslash followed by a newline joins two lines. */
	C90_CHECK(tri\
gr == 6);

	/* 5.2.1.1: the trigraph for the circumflex is the exclusive-or operator. */
	C90_CHECK((6 ??' 3) == 5);

	/* 5.2.1.1: the trigraph for the vertical bar is the inclusive-or operator. */
	C90_CHECK((4 ??! 2) == 6);

	/* 5.2.1.1: the trigraph for the tilde is the complement operator. */
	C90_CHECK(??-0 == -1);

	/* 5.2.1.1: trigraphs inside a string literal are replaced as well. */
	C90_CHECK(same_text("??(??)", "[]"));
	C90_CHECK(same_text("??<??>", "{}"));
	C90_CHECK(same_text("a??!b", "a|b"));
	C90_CHECK(same_text("??=", "#"));
	C90_CHECK(same_text("??'", "^"));
	C90_CHECK(same_text("??-", "~"));

	/* 5.2.1.1: the trigraph for the backslash begins an escape sequence in a literal. */
	C90_CHECK('??/n' == '\n');
	C90_CHECK(same_text("a??/"b", "a\"b"));
	C90_CHECK(sizeof "??/0" == 2);

	/* 5.2.1.1: a run of question marks that does not make a trigraph stays as it is. */
	C90_CHECK(same_text(text, "?" "?" "?"));
	C90_CHECK(sizeof "?\?=" == 4);

	/* 5.2.1.1: the trigraphs for the braces delimit a statement block. */
	if (text[0] == '?') ??< block_ran = 3; ??>
	C90_CHECK(block_ran == 3);
}

/* Checks that a backslash and a newline join two lines in the second phase. */
static void
check_splicing(void)
{
	int spl\
ice = 5;
	int total;
	int number;

	/* Starts the values the spliced tokens work on. */
	total = 10;
	number = 0;

	/* 5.1.1.2: a backslash and a newline inside an identifier join the lines. */
	C90_CHECK(splice == 5);

	/* 5.1.1.2: a spliced directive name is a directive. */
	C90_CHECK(SPLICED_DIRECTIVE == 11);

	/* 5.1.1.2: a splice inside an operator makes the two-character operator. */
	total +\
+;
	C90_CHECK(total == 11);

	/* 5.1.1.2: a splice inside a number keeps one constant. */
	number = 12\
34;
	C90_CHECK(number == 1234);

	/* 5.1.1.2: a splice inside a string literal disappears. */
	C90_CHECK(same_text("abc\
def", "abcdef"));

	/* 5.1.1.2: a splice inside a comment keeps the comment going. */
	number = 1; /* the comment continues \
after the splice and ends here */
	C90_CHECK(number == 1);

	/* 5.1.1.2: a splice inside a character constant disappears. */
	C90_CHECK('\
a' == 'a');
}

/* Checks that a comment is replaced by one space in the third phase. */
static void
check_comments(void)
{
	int x1;
	int y1;
	int sum;

	/* Starts the values the comments sit between. */
	x1 = 1;
	y1 = 2;
	sum = 0;

	/* 5.1.1.2: a comment between two tokens separates them. */
	sum = x1/* one */+/* two */y1;
	C90_CHECK(sum == 3);

	/* 5.1.1.2: a comment is one space, so two identifiers stay two tokens. */
	C90_CHECK(same_text(TEXT(a/**/b), "a b"));
	C90_CHECK(same_text(TEXT(a/* x */ /* y */b), "a b"));

	/* 5.1.1.2: a comment in a replacement list separates the tokens around it. */
	C90_CHECK(same_text(EXPANDED_TEXT(COMMENT_BETWEEN(a, b)), "a b"));

	/* 5.1.1.2: comments do not nest, the first closing ends the comment. */
	sum = 4; /* an inner start is plain text */
	C90_CHECK(sum == 4);

	/* 5.1.1.2: the opening of a comment inside a string is not a comment. */
	C90_CHECK(sizeof "/* not a comment */" == 20);
	C90_CHECK(same_text("/**/", "/" "**" "/"));
}

/* Checks that escape sequences are decoded before adjacent strings are joined. */
static void
check_strings(void)
{
	/* 5.1.1.2: adjacent string literals become one array in the sixth phase. */
	C90_CHECK(sizeof "ab" "cd" == 5);
	C90_CHECK(same_text("ab" "cd", "abcd"));

	/* 5.1.1.2: a hexadecimal escape ends where its literal ends, before the join. */
	C90_CHECK(sizeof "\x41" "B" == 3);
	C90_CHECK(same_text("\x41" "B", "AB"));

	/* 5.1.1.2: an escape of the null character is a character of the joined string. */
	C90_CHECK(sizeof "\0" "1" == 3);

	/* 5.1.1.2: an octal escape ends at its third digit. */
	C90_CHECK(sizeof "\1011" == 3);
	C90_CHECK(same_text("\101" "1", "A1"));

	/* 5.1.1.2: a stringized macro argument is joined with the literal after it. */
	C90_CHECK(sizeof TEXT(x) "y" == 3);
}
