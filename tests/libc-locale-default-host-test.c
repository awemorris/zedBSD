/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the locale selection of src/libc/locale.c and src/libc/locale-db.c on
 * the host: the default of an empty name, the order of the variables and the
 * names that are taken as UTF-8 locales with no record of their own.
 *
 * Every expected value is derived by hand:
 * - A program that does not call setlocale is in the POSIX locale
 *   (POSIX.1-2024 XBD 7.2), which this library names "C".
 * - An empty name takes, for each category, the first of LC_ALL, the variable
 *   of the category and LANG that is set and not empty (XBD 8.2); when there
 *   is none, the library's default, C.UTF-8.
 * - "C" and "POSIX" name the POSIX locale, whose characters are bytes
 *   (MB_CUR_MAX 1); this library names it "C".  C.UTF-8 and en_US.UTF-8 are
 *   UTF-8 locales (MB_CUR_MAX 4).
 * - A language of two or three small letters, with an optional territory of
 *   two capitals, an optional codeset that spells UTF-8 and an optional
 *   modifier, is a UTF-8 locale that keeps the name asked for; its other
 *   values are those of the C locale.  Another codeset or form is not.
 *
 * It is built by tests/libc-locale-default-host-test.sh, which gives the names
 * the library defines a zed_ prefix.
 */

#include "include/libc/locale-format.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The category numbers and masks of the library's <locale.h>. */
#define ZED_LC_CTYPE 0
#define ZED_LC_NUMERIC 1
#define ZED_LC_TIME 2
#define ZED_LC_COLLATE 3
#define ZED_LC_MONETARY 4
#define ZED_LC_MESSAGES 5
#define ZED_LC_ALL 6
#define ZED_LC_CTYPE_MASK (1 << ZED_LC_CTYPE)

/* The errno values of the library's <errno.h>. */
#define ZED_ENOENT 6
#define ZED_ENOTDIR 14

/* The flags of the library's <fcntl.h> that locale-db.c passes to open. */
#define ZED_O_CLOEXEC 0x4000
#define ZED_O_NOFOLLOW 0x40000

#define GLOBAL_LOCALE ((void *)(intptr_t)-1)

#define VALUE_COUNT 6

char *zed_setlocale(int, const char *);
void *zed_newlocale(int, const char *, void *);
const char *zed_getlocalename_l(int, void *);
void *zed_uselocale(void *);
void zed_freelocale(void *);
int zed___libc_mb_cur_max(void);
char *zed_nl_langinfo(int);
int zed_test_locale_open(const char *path, int flags, ...);

/* The record functions of locale-db.c, under the names the build gives them. */
struct zed_locale_record;
struct zed_locale_record *zed_zed_locale_record_load(const char *);
const char *zed_zed_locale_record_name(const struct zed_locale_record *);

/*
 * The values each of the three variables of the table takes; NULL means the
 * variable is unset.
 */
static const char *const values[VALUE_COUNT] = {
	NULL,
	"",
	"C",
	"POSIX",
	"C.UTF-8",
	"en_US.UTF-8",
};

/* How many checks ran and how many failed. */
static unsigned test_total;
static unsigned test_failures;

static void check_string(const char *what, const char *got, const char *expected);
static void check_number(const char *what, long got, long expected);
static void set_variable(const char *name, const char *value);
static void reset(void);
static void test_before_setlocale(void);
static void test_table(void);
static void test_table_entry(const char *all, const char *ctype, const char *lang);
static void test_other_categories(void);
static void test_one_bad_category(void);
static void test_names(void);
static void test_names_kept_apart(void);
static void test_c_utf8_spellings(void);

int *
__libc_errno_location(void)
{
	return &errno;
}

/*
 * Opens a file for locale-db.c, translating the flags and the errno values of
 * the library's ABI to and from the host's.
 */
int
zed_test_locale_open(
	const char *path,
	int flags,
	...)
{
	int host_flags;
	int descriptor;

	/* Only the flags locale-db.c uses are translated. */
	host_flags = O_RDONLY;
	if ((flags & ZED_O_CLOEXEC) != 0)
		host_flags |= O_CLOEXEC;
	if ((flags & ZED_O_NOFOLLOW) != 0)
		host_flags |= O_NOFOLLOW;

	/* Reports the failure with the library's number. */
	descriptor = open(path, host_flags);
	if (descriptor < 0 && errno == ENOENT)
		errno = ZED_ENOENT;
	else if (descriptor < 0 && errno == ENOTDIR)
		errno = ZED_ENOTDIR;
	return descriptor;
}

/* The library asks issetugid before it reads a record by a path. */
int issetugid(void);

int
issetugid(void)
{
	return 0;
}

int
main(void)
{
	/* Every check starts from an environment that names no locale. */
	unsetenv("LOCPATH");

	test_before_setlocale();
	test_table();
	test_other_categories();
	test_one_bad_category();
	test_names();
	test_names_kept_apart();
	test_c_utf8_spellings();

	printf("libc-locale-default-host-test: %u checks, %u failed\n", test_total, test_failures);
	if (test_failures != 0) {
		printf("libc-locale-default-host-test: FAIL\n");
		return 1;
	}
	printf("libc-locale-default-host-test: PASS\n");
	return 0;
}

/* Counts a check and reports a string that differs. */
static void
check_string(
	const char *what,
	const char *got,
	const char *expected)
{
	test_total++;
	if (got != NULL && expected != NULL && strcmp(got, expected) == 0)
		return;
	if (got == NULL && expected == NULL)
		return;
	test_failures++;
	printf("FAIL %s: got \"%s\", expected \"%s\"\n", what,
	       got != NULL ? got : "(null)", expected != NULL ? expected : "(null)");
}

/* Counts a check and reports a number that differs. */
static void
check_number(
	const char *what,
	long got,
	long expected)
{
	test_total++;
	if (got == expected)
		return;
	test_failures++;
	printf("FAIL %s: got %ld, expected %ld\n", what, got, expected);
}

/* Sets one variable, or unsets it for NULL. */
static void
set_variable(
	const char *name,
	const char *value)
{
	if (value == NULL)
		unsetenv(name);
	else
		setenv(name, value, 1);
}

/* Unsets every variable that selects a locale and sets the POSIX locale. */
static void
reset(void)
{
	static const char *const names[] = {
		"LC_ALL", "LANG", "LC_CTYPE", "LC_NUMERIC", "LC_TIME",
		"LC_COLLATE", "LC_MONETARY", "LC_MESSAGES",
	};
	unsigned index;

	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++)
		unsetenv(names[index]);
	(void)zed_setlocale(ZED_LC_ALL, "C");
}

/* A program that has not called setlocale is in the POSIX locale. */
static void
test_before_setlocale(void)
{
	set_variable("LANG", "C.UTF-8");
	set_variable("LC_ALL", "C.UTF-8");
	check_string("before setlocale", zed_setlocale(ZED_LC_CTYPE, NULL), "C");
	check_number("before setlocale MB_CUR_MAX", zed___libc_mb_cur_max(), 1);
}

/* Walks every combination of LC_ALL, LC_CTYPE and LANG. */
static void
test_table(void)
{
	unsigned all;
	unsigned ctype;
	unsigned lang;

	for (all = 0; all < VALUE_COUNT; all++) {
		for (ctype = 0; ctype < VALUE_COUNT; ctype++) {
			for (lang = 0; lang < VALUE_COUNT; lang++)
				test_table_entry(values[all], values[ctype], values[lang]);
		}
	}
}

/* Checks setlocale and newlocale for one combination. */
static void
test_table_entry(
	const char *all,
	const char *ctype,
	const char *lang)
{
	char what[160];
	const char *expected;
	long expected_max;
	void *object;

	/* The first of the three with a value names the locale, else C.UTF-8. */
	if (all != NULL && all[0] != '\0')
		expected = all;
	else if (ctype != NULL && ctype[0] != '\0')
		expected = ctype;
	else if (lang != NULL && lang[0] != '\0')
		expected = lang;
	else
		expected = "C.UTF-8";

	/* The POSIX locale is named C and has one byte per character. */
	if (strcmp(expected, "POSIX") == 0)
		expected = "C";
	expected_max = 4;
	if (strcmp(expected, "C") == 0)
		expected_max = 1;

	snprintf(what, sizeof(what), "LC_ALL=%s LC_CTYPE=%s LANG=%s",
		 all != NULL ? all : "(unset)", ctype != NULL ? ctype : "(unset)",
		 lang != NULL ? lang : "(unset)");
	reset();
	set_variable("LC_ALL", all);
	set_variable("LC_CTYPE", ctype);
	set_variable("LANG", lang);

	check_string(what, zed_setlocale(ZED_LC_CTYPE, ""), expected);
	check_number(what, zed___libc_mb_cur_max(), expected_max);

	object = zed_newlocale(ZED_LC_CTYPE_MASK, "", NULL);
	check_string(what, object != NULL ? zed_getlocalename_l(ZED_LC_CTYPE, object) : NULL, expected);
	if (object == NULL)
		return;
	(void)zed_uselocale(object);
	check_number(what, zed___libc_mb_cur_max(), expected_max);
	(void)zed_uselocale(GLOBAL_LOCALE);
	zed_freelocale(object);
}

/* The other categories follow the same order, shown by a few cases each. */
static void
test_other_categories(void)
{
	static const char *const variables[] = {
		"LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES",
	};
	static const int categories[] = {
		ZED_LC_NUMERIC, ZED_LC_TIME, ZED_LC_COLLATE, ZED_LC_MONETARY, ZED_LC_MESSAGES,
	};
	unsigned index;

	for (index = 0; index < sizeof(categories) / sizeof(categories[0]); index++) {
		/* Nothing set: the default. */
		reset();
		check_string(variables[index], zed_setlocale(categories[index], ""), "C.UTF-8");

		/* LANG alone. */
		reset();
		set_variable("LANG", "C");
		check_string(variables[index], zed_setlocale(categories[index], ""), "C");

		/* The category's variable before LANG. */
		reset();
		set_variable(variables[index], "POSIX");
		set_variable("LANG", "C.UTF-8");
		check_string(variables[index], zed_setlocale(categories[index], ""), "C");

		/* LC_ALL before the category's variable. */
		reset();
		set_variable(variables[index], "C");
		set_variable("LC_ALL", "C.UTF-8");
		check_string(variables[index], zed_setlocale(categories[index], ""), "C.UTF-8");
	}

	/* All six at once with nothing set. */
	reset();
	check_string("LC_ALL with nothing set", zed_setlocale(ZED_LC_ALL, ""), "C.UTF-8");
}

/* One name that cannot be selected fails all of LC_ALL and changes nothing. */
static void
test_one_bad_category(void)
{
	reset();
	set_variable("LANG", "C.UTF-8");
	set_variable("LC_TIME", "no-such-locale");
	errno = 0;
	check_string("bad LC_TIME", zed_setlocale(ZED_LC_ALL, ""), NULL);
	check_number("bad LC_TIME errno", errno, ZED_ENOENT);
	check_string("bad LC_TIME unchanged", zed_setlocale(ZED_LC_ALL, NULL), "C");
}

/* The names taken as UTF-8 locales, and those that are refused. */
static void
test_names(void)
{
	static const char *const accepted[] = {
		"en_US.UTF-8", "en_US.utf8", "en_US.UTF8", "en_US.utf-8", "en_US",
		"ja", "ja_JP.UTF-8", "fil", "sr@latin", "ca_ES.UTF-8@valencia",
		"en.UTF-8",
	};
	static const char *const refused[] = {
		"ja_JP.eucJP", "en_US.ISO8859-1", "ja_JP.UTF-8x", "en_USA",
		"english", "es_419", "../ja", "e", "en_us", "en_US.", "en_US@",
		"en-US", "xx_XX.nosuch", "no-such-locale",
	};
	unsigned index;
	const char *name;

	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		name = accepted[index];
		reset();
		check_string(name, zed_setlocale(ZED_LC_ALL, name), name);
		check_number(name, zed___libc_mb_cur_max(), 4);
		check_string(name, zed_nl_langinfo(KERN_LOCALE_KEY_CODESET), "UTF-8");

		/* The date and time format stays that of the C locale. */
		check_string(name, zed_nl_langinfo(KERN_LOCALE_KEY_D_T_FMT), "%a %b %e %H:%M:%S %Y");
	}

	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		name = refused[index];
		reset();
		errno = 0;
		check_string(name, zed_setlocale(ZED_LC_ALL, name), NULL);
		check_string(name, zed_setlocale(ZED_LC_ALL, NULL), "C");
	}
}

/* Each name keeps a locale of its own. */
static void
test_names_kept_apart(void)
{
	reset();
	set_variable("LC_CTYPE", "en_US.UTF-8");
	set_variable("LC_TIME", "ja_JP.UTF-8");
	set_variable("LANG", "C");
	check_string("mixed names", zed_setlocale(ZED_LC_ALL, ""), "en_US.UTF-8/C/ja_JP.UTF-8/C/C/C");
	check_string("LC_CTYPE keeps its name", zed_setlocale(ZED_LC_CTYPE, NULL), "en_US.UTF-8");
	check_string("LC_TIME keeps its name", zed_setlocale(ZED_LC_TIME, NULL), "ja_JP.UTF-8");
}

/*
 * Every spelling of C.UTF-8 gives the built-in locale of that name, through
 * setlocale, newlocale and the record lookup; near misses are refused.
 */
static void
test_c_utf8_spellings(void)
{
	static const char *const accepted[] = {
		"C.UTF-8", "C.utf8", "C.utf-8", "C.UTF8",
	};
	static const char *const refused[] = {
		"C.UTF-8x", "C.UTF-8@x", "c.utf8",
	};
	struct zed_locale_record *record;
	const char *name;
	unsigned index;
	void *object;

	for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); index++) {
		name = accepted[index];
		reset();
		check_string(name, zed_setlocale(ZED_LC_ALL, name), "C.UTF-8");
		check_number(name, zed___libc_mb_cur_max(), 4);

		object = zed_newlocale(ZED_LC_CTYPE_MASK, name, NULL);
		check_string(name, object != NULL ? zed_getlocalename_l(ZED_LC_CTYPE, object) : NULL, "C.UTF-8");
		if (object != NULL)
			zed_freelocale(object);

		record = zed_zed_locale_record_load(name);
		check_string(name, record != NULL ? zed_zed_locale_record_name(record) : NULL, "C.UTF-8");
	}

	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		name = refused[index];
		reset();
		errno = 0;
		check_string(name, zed_setlocale(ZED_LC_ALL, name), NULL);
		check_number(name, errno, ZED_ENOENT);
		object = zed_newlocale(ZED_LC_CTYPE_MASK, name, NULL);
		check_number(name, object == NULL, 1);
		check_number(name, zed_zed_locale_record_load(name) == NULL, 1);
	}
}
