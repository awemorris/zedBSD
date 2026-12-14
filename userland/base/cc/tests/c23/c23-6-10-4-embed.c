/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the #embed directive with its limit, prefix, suffix and
 * if_empty parameters, and the __has_embed expression.
 *
 * Clauses: 6.10.4.1 to 6.10.4.5, 6.10.2.
 *
 * The resource is the source file of this program, found through __FILE__.
 * Every file of the test programs starts with the characters of its comment
 * block, which the expected values below spell out by hand: a slash, an
 * asterisk, a new-line, a space, an asterisk, a space and the word zedBSD.
 */

#include <stddef.h>
#include "c23check.h"

/* Two tokens that are 2+2 once expanded, as in the standard's example of the limit parameter. */
#define TWO_PLUS_TWO 2+2

/* A macro that names the resource, to check the form of the directive that is macro replaced. */
#define SELF_RESOURCE __FILE__

/* The first two bytes of the source file: the slash and the asterisk that open its first comment. */
static const unsigned char first_two[] = {
#embed __FILE__ limit(2)
};

/* The first twelve bytes of the source file: a slash, an asterisk, a new-line, a space, an asterisk, a space and zedBSD. */
static const unsigned char first_twelve[] = {
#embed __FILE__ limit(12)
};

/* The first bytes through the limit with a computed value, which is 2 + 2. */
static const unsigned char computed_limit[] = {
#embed __FILE__ limit(2+2)
};

/* The limit written with a macro: the token sequence is replaced as in normal text. */
static const unsigned char macro_limit[] = {
#embed __FILE__ limit(TWO_PLUS_TWO)
};

/* The resource named by a macro, which the directive replaces first. */
static const unsigned char through_macro[] = {
#embed SELF_RESOURCE limit(3)
};

/* The elements with the prefix before and the suffix after. */
static const unsigned char with_prefix_suffix[] = {
#embed __FILE__ limit(2) prefix(1, 2, ) suffix(, 3, 4)
};

/* The elements with an empty prefix and suffix, which add nothing. */
static const unsigned char with_empty_parameters[] = {
#embed __FILE__ limit(2) prefix() suffix()
};

/* An empty resource: the prefix and suffix are ignored and the if_empty tokens replace the directive. */
static const unsigned char empty_resource[] = {
#embed __FILE__ limit(0) prefix(9, ) suffix(, 9) if_empty(5)
};

/* An empty resource with no if_empty: the directive expands to nothing, so the array has one element. */
static const unsigned char nothing_after[] = {
#embed __FILE__ limit(0)
	42
};

/* A resource that is not empty ignores the if_empty parameter. */
static const unsigned char not_empty[] = {
#embed __FILE__ limit(1) if_empty(7, 7, 7)
};

/* The whole file, to check its end. */
static const unsigned char whole_file[] = {
#embed __FILE__
};

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the elements of the directive and the parameter limit. */
static void check_limit(void);

/* Checks the parameters prefix, suffix and if_empty. */
static void check_prefix_suffix(void);

/* Checks the directive as an initializer of the objects that are not arrays. */
static void check_non_arrays(void);

/* Checks the expression __has_embed and the macros of its values. */
static void check_has_embed(void);

/* Checks the whole resource. */
static void check_whole_resource(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_limit();
	check_prefix_suffix();
	check_non_arrays();
	check_has_embed();
	check_whole_resource();

	/* Confirms that every group of checks ran. */
	C23_CHECK(groups_run == 5);

	/* Reports the checks of this program. */
	status = c23_finish("c23-6-10-4-embed");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the elements of the directive and the parameter limit. */
static void
check_limit(void)
{
	/* 6.10.4.2p4: the resource width is the embed element width times the limit, so two bytes for limit(2). */
	C23_CHECK(sizeof(first_two) == 2);
	C23_CHECK(first_two[0] == '/');
	C23_CHECK(first_two[1] == '*');

	/* 6.10.4.1p10: the element values are those of the bytes of the resource, in the range 0 to 255. */
	C23_CHECK(sizeof(first_twelve) == 12);
	C23_CHECK(first_twelve[0] == '/');
	C23_CHECK(first_twelve[1] == '*');
	C23_CHECK(first_twelve[2] == '\n');
	C23_CHECK(first_twelve[3] == ' ');
	C23_CHECK(first_twelve[4] == '*');
	C23_CHECK(first_twelve[5] == ' ');
	C23_CHECK(first_twelve[6] == 'z');
	C23_CHECK(first_twelve[7] == 'e');
	C23_CHECK(first_twelve[8] == 'd');
	C23_CHECK(first_twelve[9] == 'B');
	C23_CHECK(first_twelve[10] == 'S');
	C23_CHECK(first_twelve[11] == 'D');

	/* 6.10.4.2p3: the constant expression of limit is evaluated as in conditional inclusion. */
	C23_CHECK(sizeof(computed_limit) == 4);
	C23_CHECK(computed_limit[3] == ' ');

	/* 6.10.4.2 EXAMPLE 2: the token sequence of the limit is macro replaced, so TWO_PLUS_TWO is 4. */
	C23_CHECK(sizeof(macro_limit) == 4);
	C23_CHECK(macro_limit[0] == '/');
	C23_CHECK(macro_limit[3] == ' ');

	/* 6.10.4.1p11: the tokens after embed are macro replaced to a form that names the resource. */
	C23_CHECK(sizeof(through_macro) == 3);
	C23_CHECK(through_macro[2] == '\n');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the parameters prefix, suffix and if_empty. */
static void
check_prefix_suffix(void)
{
	/* 6.10.4.3p2 and 6.10.4.4p2: the prefix is placed before the elements and the suffix after them. */
	C23_CHECK(sizeof(with_prefix_suffix) == 6);
	C23_CHECK(with_prefix_suffix[0] == 1);
	C23_CHECK(with_prefix_suffix[1] == 2);
	C23_CHECK(with_prefix_suffix[2] == '/');
	C23_CHECK(with_prefix_suffix[3] == '*');
	C23_CHECK(with_prefix_suffix[4] == 3);
	C23_CHECK(with_prefix_suffix[5] == 4);

	/* 6.10.4.3p2: an empty prefix and an empty suffix place no token. */
	C23_CHECK(sizeof(with_empty_parameters) == 2);
	C23_CHECK(with_empty_parameters[1] == '*');

	/* 6.10.4.5p3: for an empty resource, if_empty replaces the directive, and prefix and suffix are ignored. */
	C23_CHECK(sizeof(empty_resource) == 1);
	C23_CHECK(empty_resource[0] == 5);

	/* 6.10.4.1p7: for an empty resource with no if_empty, the token sequence is empty. */
	C23_CHECK(sizeof(nothing_after) == 1);
	C23_CHECK(nothing_after[0] == 42);

	/* 6.10.4.5p2: if the resource is not empty, if_empty has no effect. */
	C23_CHECK(sizeof(not_empty) == 1);
	C23_CHECK(not_empty[0] == '/');

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the directive as an initializer of the objects that are not arrays. */
static void
check_non_arrays(void)
{
	/* 6.10.4.1 EXAMPLE 3: a scalar initialized from a single element, with the braces kept. */
	int braced = {
#embed __FILE__ limit(1)
	};

	/* 6.10.4.1 EXAMPLE 3: a scalar initialized from a single element, with the braces elided. */
	int plain =
#embed __FILE__ limit(1)
	;

	/* 6.10.4.1 EXAMPLE 3: a structure is initialized in order from the comma-separated list of elements. */
	struct pair {
		int first;
		int second;
	} pair_value = {
#embed __FILE__ limit(2)
	};

	/* 6.10.4.1 EXAMPLE 3: with a nested aggregate, the elements initialize each member in order. */
	struct nested {
		unsigned char bytes[2];
		int last;
	} nested_value = {
#embed __FILE__ limit(3)
	};

	/* 6.10.4.5 EXAMPLE 1: the directive of an empty resource is replaced by the if_empty tokens, so it gives a value. */
	int returned =
#embed __FILE__ limit(0) prefix(1) if_empty(0)
	;

	/* 6.10.4.1p10: the values are the code of the byte '/', 47, and of the byte '*', 42. */
	C23_CHECK(braced == 47);
	C23_CHECK(plain == 47);
	C23_CHECK(pair_value.first == 47);
	C23_CHECK(pair_value.second == 42);
	C23_CHECK(nested_value.bytes[0] == 47);
	C23_CHECK(nested_value.bytes[1] == 42);
	C23_CHECK(nested_value.last == 10);

	/* 6.10.4.5 EXAMPLE 1: the prefix is ignored for the empty resource, so the value is 0. */
	C23_CHECK(returned == 0);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the expression __has_embed and the macros of its values. */
static void
check_has_embed(void)
{
	/* 6.10.10.2: the macros for the values of __has_embed are 0, 1 and 2. */
	C23_CHECK(__STDC_EMBED_NOT_FOUND__ == 0);
	C23_CHECK(__STDC_EMBED_FOUND__ == 1);
	C23_CHECK(__STDC_EMBED_EMPTY__ == 2);

	/* 6.10.2p7: a resource that is found and not empty gives __STDC_EMBED_FOUND__. */
#if __has_embed(__FILE__) == __STDC_EMBED_FOUND__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.2p7: a resource that is found and is empty, by limit(0), gives __STDC_EMBED_EMPTY__. */
#if __has_embed(__FILE__ limit(0)) == __STDC_EMBED_EMPTY__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.2p7: a limit that is not zero does not make the resource empty. */
#if __has_embed(__FILE__ limit(3)) == __STDC_EMBED_FOUND__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.2p7: a resource that is not found gives __STDC_EMBED_NOT_FOUND__. */
#if __has_embed(<no_such_resource.bin>) == __STDC_EMBED_NOT_FOUND__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.2p7: the quoted form of a resource that is not found gives __STDC_EMBED_NOT_FOUND__. */
#if __has_embed("no_such_resource_quoted.bin") == __STDC_EMBED_NOT_FOUND__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.2p7: the standard parameters in the expression are supported, so the result is found. */
#if __has_embed(__FILE__ limit(2) prefix(1,) suffix(,2) if_empty(3)) == __STDC_EMBED_FOUND__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* 6.10.2p8: a parameter that is not recognized makes the expression give __STDC_EMBED_NOT_FOUND__. */
#if __has_embed(__FILE__ vendor::no_such_parameter(1)) == __STDC_EMBED_NOT_FOUND__
	C23_CHECK(1);
#else
	C23_CHECK(0);
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the whole resource. */
static void
check_whole_resource(void)
{
	/* 6.10.4.1p10: without a limit the directive gives every byte, so the array is as long as the file. */
	C23_CHECK(sizeof(whole_file) > 100);
	C23_CHECK(whole_file[0] == '/');
	C23_CHECK(whole_file[1] == '*');

	/* 6.10.4.1p10: the last byte of the file is the new-line that ends its last line, after the closing brace. */
	C23_CHECK(whole_file[sizeof(whole_file) - 1] == '\n');
	C23_CHECK(whole_file[sizeof(whole_file) - 2] == '}');

	/* Records that this group of checks ran. */
	groups_run++;
}
