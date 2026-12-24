/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of regfree (src/libc/regex).  The sources are compiled with
 * regcomp and regfree renamed to zed_regcomp and zed_regfree over the
 * zedBSD headers.  After regfree the compiled expression is empty, so a
 * second regfree frees nothing again; under AddressSanitizer a second free
 * of the same memory stops the run.
 */

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static int failures;

/* The collation lookups regcomp makes for [.x.] and [=x=], which the pattern below does not use. */
int
__zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count)
{
	(void)locale;
	(void)name;
	(void)length;
	(void)sequence;
	(void)count;
	return -1;
}

int
__zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity)
{
	(void)locale;
	(void)character;
	(void)out;
	(void)capacity;
	return -1;
}

#ifdef REGFREE_WITHOUT_LOCALE
/*
 * What MB_CUR_MAX of the zedBSD headers calls, for a link without the library's
 * locale.c; the patterns below are ASCII.
 */
size_t
__libc_mb_cur_max(void)
{
	return 1;
}
#endif

#define CHECK(cond)							\
	do {								\
		if (!(cond)) {						\
			printf("FAIL line %d: %s\n", __LINE__, #cond);	\
			failures++;					\
		}							\
	} while (0)

int
main(void)
{
	regex_t compiled;
	int status;

	status = regcomp(&compiled, "a(b|c)*d", REG_EXTENDED);
	CHECK(status == 0);
	CHECK(compiled.__compiled != NULL);

	/* regfree empties the structure, and a second regfree is harmless. */
	regfree(&compiled);
	CHECK(compiled.__compiled == NULL);
	regfree(&compiled);
	CHECK(compiled.__compiled == NULL);

	/* A pattern that does not compile leaves nothing to free either. */
	status = regcomp(&compiled, "a(", REG_EXTENDED);
	CHECK(status != 0);
	regfree(&compiled);
	CHECK(compiled.__compiled == NULL);

	if (failures != 0) {
		printf("libc-regfree-host-test: %d checks failed\n", failures);
		return 1;
	}
	printf("libc-regfree-host-test: all passed\n");
	return 0;
}
