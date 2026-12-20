/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface of the regular expression matcher: compiling, matching and freeing.
 */

#include "src/libc/regex/rx-search.h"

#include <regex.h>

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_match(const struct zed_rx_compiled *compiled,
		const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch,
		int force_search)
{
	/* The arguments are not used until the function is written. */
	(void)compiled;
	(void)subject;
	(void)nmatch;
	(void)pmatch;
	(void)force_search;

	/* Reports that nothing matches, as the function is not written yet. */
	return REG_NOMATCH;
}

/*
 * Stands in for the function until it is written.
 */
int
regcomp(regex_t *compiled, const char *pattern, int cflags)
{
	/* The arguments are not used until the function is written. */
	(void)compiled;
	(void)pattern;
	(void)cflags;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
regexec(const regex_t *compiled, const char *string, size_t nmatch,
		regmatch_t *pmatch, int eflags)
{
	/* The arguments are not used until the function is written. */
	(void)compiled;
	(void)string;
	(void)nmatch;
	(void)pmatch;
	(void)eflags;

	/* Reports that nothing matches, as the function is not written yet. */
	return REG_NOMATCH;
}

/*
 * Stands in for the function until it is written.
 */
void
regfree(regex_t *compiled)
{
	/* The arguments are not used until the function is written. */
	(void)compiled;
}
