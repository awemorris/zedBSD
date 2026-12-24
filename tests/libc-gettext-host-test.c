/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the gettext family of src/libc/locale.c on the host.
 *
 * The test writes message catalogs of its own, binds a text domain to them,
 * and checks which message each call gives for the locale of the category, the
 * LANGUAGE list, the name of the category in the catalog's path and the plural
 * expression of a catalog's Plural-Forms header.  Every expected string is
 * derived by hand from XSH gettext and from the plural expression written in
 * the catalog; none is copied from an output of the code.
 *
 * With the argument "missing" it checks instead that a catalog that was not
 * there is not opened again until setlocale or bindtextdomain forgets it,
 * that a relative path and a path too long are not remembered, that the 32
 * remembered paths give way to newer ones, and that a lookup under way during
 * a forget remembers nothing.  Those checks run in a process of their own, so
 * that the cache is empty.
 *
 * With the argument "nlspath" it runs the checks of NLSPATH instead: the
 * templates of NLSPATH in the gettext family and in catopen (which
 * src/libc/catalog.c and src/libc/locale.c share) and the default path of
 * catopen, which the build points at a directory of the test.  The two sets
 * run in two processes because the cache of message catalogs in locale.c holds
 * only 16 files and never gives one up.
 *
 * It is built by tests/libc-gettext-host-test.sh, which gives the names the
 * library defines a zed_ prefix and renames the open of locale.c to
 * zed_test_locale_open.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "include/libc/catalog-format.h"

#define CATEGORY_CTYPE 0
#define CATEGORY_TIME 2
#define CATEGORY_MESSAGES 5
#define CATEGORY_ALL 6
#define MASK_MESSAGES (1 << CATEGORY_MESSAGES)

char *zed_setlocale(int, const char *);
char *zed_bindtextdomain(const char *, const char *);
char *zed_textdomain(const char *);
char *zed_dcgettext(const char *, const char *, int);
char *zed_dgettext(const char *, const char *);
char *zed_dcngettext(const char *, const char *, const char *, unsigned long,
		     int);
char *zed_dngettext(const char *, const char *, const char *, unsigned long);
char *zed_dcgettext_l(const char *, const char *, int, void *);
void *zed_newlocale(int, const char *, void *);
void *zed_catopen(const char *, int);
char *zed_catgets(void *, int, int, const char *);
int zed_catclose(void *);

#define NL_CAT_LOCALE 1

/*
 * The values of the library's ABI that differ from the host's.
 *
 * src/libc/catalog.c is built with the zedBSD headers, so the errno values it
 * sets and the flags it passes to open are the library's, not the host's.
 */
#define ZED_ENOENT 6
#define ZED_ENOTDIR 14
#define ZED_EMFILE 46
#define ZED_O_CLOEXEC 0x4000
#define ZED_O_NOFOLLOW 0x40000

#define GLOBAL_LOCALE ((void *)(intptr_t)-1)

int *
__libc_errno_location(void)
{
	return &errno;
}

/*
 * Opens a file for catopen, translating the flags of the library's ABI.
 *
 * tests/libc-gettext-host-test.sh builds catalog.c with open renamed to this
 * function.  Only the flags catopen uses (read only, close on exec, no
 * following of a symbolic link) are translated.
 */
int
zed_test_open(const char *path, int flags)
{
	int host_flags = O_RDONLY;

	if ((flags & ZED_O_CLOEXEC) != 0)
		host_flags |= O_CLOEXEC;
	if ((flags & ZED_O_NOFOLLOW) != 0)
		host_flags |= O_NOFOLLOW;
	return open(path, host_flags);
}

/* How many files locale.c tried to open since a check last set this to 0. */
static unsigned test_opens;

/* The errno every open of locale.c fails with, or 0 to open the file. */
static int test_open_error;

/*
 * While a path that holds this is opened, a bindtextdomain forgets the missing
 * paths before the open answers, as another thread may; NULL for none.
 */
static const char *test_forget_during;

/*
 * Opens a message catalog for locale.c, counting the tries and reporting a
 * failure with the errno value of the library's ABI.  Only O_RDONLY, which is
 * 0 in both, is passed.
 */
int zed_test_locale_open(const char *path, int flags, ...);

int
zed_test_locale_open(
	const char *path,
	int flags,
	...)
{
	int descriptor;

	test_opens++;
	if (test_forget_during != NULL && strstr(path, test_forget_during) != NULL)
		(void)zed_bindtextdomain("other", "/nowhere");
	if (test_open_error != 0) {
		errno = test_open_error;
		return -1;
	}

	/* Reports the failure with the library's number. */
	descriptor = open(path, flags);
	if (descriptor < 0 && errno == ENOENT)
		errno = ZED_ENOENT;
	else if (descriptor < 0 && errno == ENOTDIR)
		errno = ZED_ENOTDIR;
	return descriptor;
}

/*
 * Tells the library whether the process runs with privileges.
 *
 * The library calls secure_getenv for NLSPATH; the real one answers NULL for a
 * process started setuid.  1 makes this stand-in answer NULL, 0 makes it read
 * the environment.
 */
static int test_secure;

char *
secure_getenv(const char *name)
{
	if (test_secure != 0)
		return NULL;
	return getenv(name);
}

/*
 * The library asks issetugid before it reads a locale record by a path
 * (locale-db.c); the host's C library has none.  This program is not secure.
 */
int issetugid(void);

int
issetugid(void)
{
	return 0;
}

static unsigned test_total;
static unsigned test_failures;
static const char *root;

static void
check_string(const char *what, const char *got, const char *expected)
{
	test_total++;
	if (got == NULL || strcmp(got, expected) != 0) {
		test_failures++;
		printf("FAIL %s: got \"%s\", expected \"%s\"\n", what,
		       got != NULL ? got : "(null)", expected);
	}
}

struct entry {
	const char *original;
	size_t original_length;
	const char *translation;
	size_t translation_length;
};

/* An entry of a catalog; the strings may hold a null byte. */
#define ENTRY(original, translation)                                        \
	{ original, sizeof(original) - 1U, translation,                     \
	  sizeof(translation) - 1U }

static void
put_word(unsigned char *at, uint32_t value)
{
	at[0] = (unsigned char)value;
	at[1] = (unsigned char)(value >> 8);
	at[2] = (unsigned char)(value >> 16);
	at[3] = (unsigned char)(value >> 24);
}

static void
make_directories(const char *path)
{
	char partial[1024];
	size_t index;

	for (index = 1; path[index] != '\0'; index++) {
		if (path[index] != '/')
			continue;
		memcpy(partial, path, index);
		partial[index] = '\0';
		(void)mkdir(partial, 0755);
	}
}

/*
 * Writes a little endian message catalog to the file path.
 */
static void
write_catalog_at(const char *path, const struct entry *entries, unsigned count)
{
	unsigned char *data;
	size_t size = 28U + 16U * count;
	size_t at;
	unsigned index;
	FILE *file;

	for (index = 0; index < count; index++)
		size += entries[index].original_length + 1U +
			entries[index].translation_length + 1U;
	data = calloc(1, size);
	if (data == NULL)
		exit(2);
	put_word(data, 0x950412deU);
	put_word(data + 8, count);
	put_word(data + 12, 28U);
	put_word(data + 16, 28U + 8U * count);
	at = 28U + 16U * count;
	for (index = 0; index < count; index++) {
		put_word(data + 28U + index * 8U,
			 (uint32_t)entries[index].original_length);
		put_word(data + 28U + index * 8U + 4U, (uint32_t)at);
		memcpy(data + at, entries[index].original,
		       entries[index].original_length);
		at += entries[index].original_length + 1U;
		put_word(data + 28U + 8U * count + index * 8U,
			 (uint32_t)entries[index].translation_length);
		put_word(data + 28U + 8U * count + index * 8U + 4U,
			 (uint32_t)at);
		memcpy(data + at, entries[index].translation,
		       entries[index].translation_length);
		at += entries[index].translation_length + 1U;
	}
	make_directories(path);
	file = fopen(path, "wb");
	if (file == NULL || fwrite(data, 1, size, file) != size ||
	    fclose(file) != 0) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	free(data);
}

/*
 * Writes a little endian message catalog to root/locale/category/domain.mo.
 */
static void
write_catalog(const char *locale, const char *category, const char *domain,
	      const struct entry *entries, unsigned count)
{
	char path[1024];

	snprintf(path, sizeof(path), "%s/%s/%s/%s.mo", root, locale, category,
		 domain);
	write_catalog_at(path, entries, count);
}

static void
language(const char *value)
{
	if (value == NULL)
		unsetenv("LANGUAGE");
	else
		setenv("LANGUAGE", value, 1);
}

/*
 * The Russian rule for three forms; n = 1, 21, 101 take the first form,
 * 2 to 4 (not 12 to 14) the second and the rest the third.
 */
#define RUSSIAN                                                             \
	"Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : "      \
	"n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);\n"

static void
write_catalogs(void)
{
	/* "xx": three forms by the Russian rule. */
	static const struct entry xx[] = {
	    ENTRY("", "Content-Type: text/plain; charset=UTF-8\n" RUSSIAN),
	    ENTRY("hello", "XX-hello"),
	    ENTRY("apple\0apples", "XXa0\0XXa1\0XXa2"),
	};
	/* "yy": one form. */
	static const struct entry yy[] = {
	    ENTRY("", "Plural-Forms: nplurals=1; plural=0;\n"),
	    ENTRY("hello", "YY-hello"),
	    ENTRY("only", "YY-only"),
	    ENTRY("apple\0apples", "YYa0"),
	};
	static const struct entry xx_time[] = {
	    ENTRY("hello", "XX-time-hello"),
	};
	static const struct entry zz_zz[] = {
	    ENTRY("hello", "ZZ-hello"),
	};
	static const struct entry zz[] = {
	    ENTRY("hello", "zz-lang"),
	};
	/* "ww": two forms where 0 and 1 take the first. */
	static const struct entry ww[] = {
	    ENTRY("", "Plural-Forms: nplurals=2; plural=n>1;\n"),
	    ENTRY("apple\0apples", "WWa0\0WWa1"),
	};
	/* "vv": no Plural-Forms line, so two forms where only 1 is first. */
	static const struct entry vv[] = {
	    ENTRY("", "Content-Type: text/plain\n"),
	    ENTRY("apple\0apples", "VVa0\0VVa1"),
	};
	/* "uu": an expression that divides by zero. */
	static const struct entry uu[] = {
	    ENTRY("", "Plural-Forms: nplurals=2; plural=n/0;\n"),
	    ENTRY("apple\0apples", "UUa0\0UUa1"),
	};
	/* "ss": an expression that cannot be read. */
	static const struct entry ss[] = {
	    ENTRY("", "Plural-Forms: nplurals=2; plural=(n;\n"),
	    ENTRY("apple\0apples", "SSa0\0SSa1"),
	};
	/* "rr": a result beyond nplurals selects the first form. */
	static const struct entry rr[] = {
	    ENTRY("", "Plural-Forms: nplurals=2; plural=n*3;\n"),
	    ENTRY("apple\0apples", "RRa0\0RRa1"),
	};
	/*
	 * "tt": precedence and associativity.  8-3-2 is 3 when - binds to
	 * the left (and 7 when to the right); 1+2*3 is 7, not 9.
	 */
	static const struct entry tt[] = {
	    ENTRY("", "Other: x\nPlural-Forms: nplurals=8; plural=n+1*2==4 ? "
		      "6 : !n ? 1 : n==5 ? 1+2*3 : 8-3-2;\nMore: y\n"),
	    ENTRY("apple\0apples", "T0\0T1\0T2\0T3\0T4\0T5\0T6\0T7"),
	};
	static const struct entry cu_messages[] = {
	    ENTRY("hello", "CU-msg"),
	};
	static const struct entry cu_time[] = {
	    ENTRY("hello", "CU-time"),
	};
	static const struct entry aq[] = {
	    ENTRY("hello", "AQ-hello"),
	};
	static const struct entry up[] = {
	    ENTRY("hello", "UP-hello"),
	};
	static const struct entry xx_two[] = {
	    ENTRY("hello", "XX2-hello"),
	};

	write_catalog("xx", "LC_MESSAGES", "dom", xx, 3);
	write_catalog("yy", "LC_MESSAGES", "dom", yy, 4);
	write_catalog("xx", "LC_TIME", "dom", xx_time, 1);
	write_catalog("zz_ZZ", "LC_MESSAGES", "dom", zz_zz, 1);
	write_catalog("zz", "LC_MESSAGES", "dom", zz, 1);
	write_catalog("ww", "LC_MESSAGES", "dom", ww, 2);
	write_catalog("vv", "LC_MESSAGES", "dom", vv, 2);
	write_catalog("uu", "LC_MESSAGES", "dom", uu, 2);
	write_catalog("ss", "LC_MESSAGES", "dom", ss, 2);
	write_catalog("rr", "LC_MESSAGES", "dom", rr, 2);
	write_catalog("tt", "LC_MESSAGES", "dom", tt, 2);
	write_catalog("C.UTF-8", "LC_MESSAGES", "dom", cu_messages, 1);
	write_catalog("C.UTF-8", "LC_TIME", "dom", cu_time, 1);
	write_catalog("xx", "LC_MESSAGES", "dom2", xx_two, 1);
	/* A directory "a" for a name with a slash, and a catalog that the name ".." reaches. */
	write_catalog("a/q", "LC_MESSAGES", "dom", aq, 1);
	write_catalog("..", "LC_MESSAGES", "dom", up, 1);
}

static void
test_c_locale(void)
{
	/* The locale is C: LANGUAGE and the catalogs are not looked at. */
	language("xx");
	check_string("C locale ignores LANGUAGE",
		     zed_dgettext("dom", "hello"), "hello");
	check_string("C locale, category", zed_dcgettext("dom", "hello",
							 CATEGORY_TIME),
		     "hello");
	check_string("C locale, plural n=2",
		     zed_dngettext("dom", "apple", "apples", 2), "apples");
	check_string("C locale, plural n=1",
		     zed_dngettext("dom", "apple", "apples", 1), "apple");
	language(NULL);
}

static void
test_categories(void)
{
	/* Only the messages category is C.UTF-8; the others stay C. */
	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	language(NULL);
	check_string("dgettext uses LC_MESSAGES",
		     zed_dgettext("dom", "hello"), "CU-msg");
	check_string("dcgettext LC_MESSAGES",
		     zed_dcgettext("dom", "hello", CATEGORY_MESSAGES),
		     "CU-msg");
	check_string("dcgettext of a category whose locale is C",
		     zed_dcgettext("dom", "hello", CATEGORY_TIME), "hello");
	zed_setlocale(CATEGORY_TIME, "C.UTF-8");
	check_string("dcgettext reads the LC_TIME directory",
		     zed_dcgettext("dom", "hello", CATEGORY_TIME), "CU-time");
	check_string("dgettext still reads LC_MESSAGES",
		     zed_dgettext("dom", "hello"), "CU-msg");
	check_string("category without a catalog",
		     zed_dcgettext("dom", "hello", CATEGORY_CTYPE), "hello");
	check_string("LC_ALL gives the message identifier",
		     zed_dcgettext("dom", "hello", CATEGORY_ALL), "hello");
	zed_setlocale(CATEGORY_TIME, "C");
	check_string("dcgettext_l uses the given locale",
		     zed_dcgettext_l("dom", "hello", CATEGORY_MESSAGES,
				     zed_newlocale(MASK_MESSAGES, "C.UTF-8",
						   NULL)),
		     "CU-msg");
	check_string("an explicit locale is not the global one",
		     zed_dcgettext_l("dom", "hello", CATEGORY_TIME,
				     GLOBAL_LOCALE),
		     "hello");
}

static void
test_language_list(void)
{
	/* The locale of the messages category is C.UTF-8 here. */
	language("qq:xx:yy");
	check_string("LANGUAGE skips a missing catalog",
		     zed_dgettext("dom", "hello"), "XX-hello");
	language("xx:yy");
	check_string("LANGUAGE, the next name has the message",
		     zed_dgettext("dom", "only"), "YY-only");
	language("yy:xx");
	check_string("LANGUAGE, the order is kept",
		     zed_dgettext("dom", "hello"), "YY-hello");
	language("qq");
	check_string("LANGUAGE with no catalog falls back to the locale",
		     zed_dgettext("dom", "hello"), "CU-msg");
	language("xx:yy");
	check_string("no name has the message, the locale is tried",
		     zed_dgettext("dom", "nothing"), "nothing");
	language("");
	check_string("an empty LANGUAGE is not used",
		     zed_dgettext("dom", "hello"), "CU-msg");
	language("::xx");
	check_string("empty names of LANGUAGE are skipped",
		     zed_dgettext("dom", "hello"), "XX-hello");
	language("C:xx");
	check_string("a C name ends the list", zed_dgettext("dom", "hello"),
		     "hello");
	language("POSIX:xx");
	check_string("a POSIX name ends the list",
		     zed_dgettext("dom", "hello"), "hello");
	language("..:xx");
	check_string("a name that starts with a dot is skipped",
		     zed_dgettext("dom", "hello"), "XX-hello");
	language("a/../yy:xx");
	check_string("a name with a slash is skipped",
		     zed_dgettext("dom", "hello"), "XX-hello");
	language("zz_ZZ.UTF-8@euro:xx");
	check_string("a name loses the modifier, the codeset",
		     zed_dgettext("dom", "hello"), "ZZ-hello");
	language("zz_YY.UTF-8:xx");
	check_string("a name loses the territory",
		     zed_dgettext("dom", "hello"), "zz-lang");
	language("xx");
	check_string("LANGUAGE for the LC_TIME catalog",
		     zed_dcgettext("dom", "hello", CATEGORY_TIME),
		     "hello");
	zed_setlocale(CATEGORY_TIME, "C.UTF-8");
	check_string("LANGUAGE for the LC_TIME catalog (locale not C)",
		     zed_dcgettext("dom", "hello", CATEGORY_TIME),
		     "XX-time-hello");
	zed_setlocale(CATEGORY_TIME, "C");
	language(NULL);
}

static void
check_opens(const char *what, unsigned expected)
{
	test_total++;
	if (test_opens != expected) {
		test_failures++;
		printf("FAIL %s: %u opens, expected %u\n", what, test_opens,
		       expected);
	}
	test_opens = 0;
}

/*
 * The lookup of a domain in C.UTF-8 tries the catalogs of C.UTF-8 and of C, so
 * a domain without one costs two opens the first time and none after it.
 */
static void
test_missing_catalog(void)
{
	static const struct entry late[] = {ENTRY("hello", "LATE-hello")};
	static const struct entry later[] = {ENTRY("hello", "LATER-hello")};
	static const struct entry busy[] = {ENTRY("hello", "BUSY-hello")};
	static const struct entry found[] = {ENTRY("hello", "XX-long")};
	char long_directory[252];
	char templates[1024];
	char domain[16];
	unsigned index;

	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	zed_bindtextdomain("late", root);
	test_opens = 0;
	check_string("no catalog", zed_dgettext("late", "hello"), "hello");
	check_opens("no catalog", 2);
	check_string("no catalog again", zed_dgettext("late", "hello"), "hello");
	check_opens("no catalog again", 0);

	/* A catalog put in place later is seen only after a forget. */
	write_catalog("C.UTF-8", "LC_MESSAGES", "late", late, 1);
	check_string("catalog put in place later", zed_dgettext("late", "hello"),
		     "hello");
	(void)zed_setlocale(CATEGORY_MESSAGES, NULL);
	check_string("a query does not forget", zed_dgettext("late", "hello"),
		     "hello");
	check_opens("a query does not forget", 0);
	zed_bindtextdomain("late", root);
	check_string("after bindtextdomain", zed_dgettext("late", "hello"),
		     "LATE-hello");

	/* A successful setlocale forgets too. */
	zed_bindtextdomain("later", root);
	check_string("no catalog yet", zed_dgettext("later", "hello"), "hello");
	write_catalog("C.UTF-8", "LC_MESSAGES", "later", later, 1);
	check_string("still remembered", zed_dgettext("later", "hello"), "hello");
	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	check_string("after setlocale", zed_dgettext("later", "hello"),
		     "LATER-hello");

	/* A failure other than a missing file is not remembered. */
	zed_bindtextdomain("busy", root);
	write_catalog("C.UTF-8", "LC_MESSAGES", "busy", busy, 1);
	test_open_error = ZED_EMFILE;
	check_string("out of descriptors", zed_dgettext("busy", "hello"), "hello");
	test_open_error = 0;
	check_string("descriptors again", zed_dgettext("busy", "hello"),
		     "BUSY-hello");

	/* A relative path names another file after a chdir, so it is opened again. */
	zed_bindtextdomain("near", "no-such-directory");
	(void)zed_dgettext("near", "hello");
	test_opens = 0;
	(void)zed_dgettext("near", "hello");
	check_opens("a relative path", 2);

	/*
	 * A path longer than the table keeps is opened again: the first
	 * template of NLSPATH makes such a path and the second has the catalog,
	 * which is cached once found.
	 */
	memset(long_directory, 'x', sizeof(long_directory) - 1U);
	long_directory[0] = '/';
	long_directory[sizeof(long_directory) - 1U] = '\0';
	write_catalog("xx", "LC_MESSAGES", "long", found, 1);
	snprintf(templates, sizeof(templates), "%s/%%N.mo:%s/xx/LC_MESSAGES/%%N.mo", long_directory, root);
	setenv("NLSPATH", templates, 1);
	check_string("after a long path", zed_dgettext("long", "hello"), "XX-long");
	test_opens = 0;
	check_string("after a long path again", zed_dgettext("long", "hello"), "XX-long");
	check_opens("a long path", 1);
	unsetenv("NLSPATH");

	/*
	 * The table keeps 32 paths, and each of these domains costs two: sixteen
	 * fill it, and the next takes the place of the first.
	 */
	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	test_opens = 0;
	for (index = 0; index < 16U; index++) {
		snprintf(domain, sizeof(domain), "absent%02u", index);
		(void)zed_dgettext(domain, "hello");
	}
	check_opens("sixteen domains without a catalog", 32);
	(void)zed_dgettext("absent00", "hello");
	check_opens("the first of a full table", 0);
	(void)zed_dgettext("absent16", "hello");
	check_opens("a seventeenth domain", 2);
	(void)zed_dgettext("absent00", "hello");
	check_opens("the first, replaced", 2);
	(void)zed_dgettext("absent15", "hello");
	check_opens("the sixteenth, still known", 0);

	/* A lookup under way while the paths are forgotten remembers nothing. */
	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	test_forget_during = "/raced.mo";
	(void)zed_dgettext("raced", "hello");
	test_forget_during = NULL;
	test_opens = 0;
	(void)zed_dgettext("raced", "hello");
	check_opens("after a forget during the open", 2);
}

static void
test_directory(void)
{
	char directory[1024];

	language("xx");
	snprintf(directory, sizeof(directory), "%s//", root);
	zed_bindtextdomain("dom2", directory);
	check_string("directory with trailing slashes",
		     zed_dgettext("dom2", "hello"), "XX2-hello");
	language(NULL);
	/* The default domain is "messages". */
	check_string("textdomain default",
		     zed_textdomain(NULL), "messages");
}

static void
plural(const char *locale_list, unsigned long n, const char *expected)
{
	char what[80];

	language(locale_list);
	snprintf(what, sizeof(what), "plural %s n=%lu", locale_list, n);
	check_string(what, zed_dngettext("dom", "apple", "apples", n),
		     expected);
}

static void
test_plural(void)
{
	/* Russian: 1, 21, 101 first; 2-4, 22-24 second; the rest third. */
	plural("xx", 0, "XXa2");
	plural("xx", 1, "XXa0");
	plural("xx", 2, "XXa1");
	plural("xx", 4, "XXa1");
	plural("xx", 5, "XXa2");
	plural("xx", 11, "XXa2");
	plural("xx", 12, "XXa2");
	plural("xx", 21, "XXa0");
	plural("xx", 22, "XXa1");
	plural("xx", 100, "XXa2");
	plural("xx", 101, "XXa0");
	plural("xx", 111, "XXa2");
	plural("xx", 112, "XXa2");
	/* One form: every n selects it. */
	plural("yy", 0, "YYa0");
	plural("yy", 1, "YYa0");
	plural("yy", 7, "YYa0");
	/* n>1: 0 and 1 take the first form. */
	plural("ww", 0, "WWa0");
	plural("ww", 1, "WWa0");
	plural("ww", 2, "WWa1");
	/* No header line: only 1 takes the first form. */
	plural("vv", 0, "VVa1");
	plural("vv", 1, "VVa0");
	plural("vv", 2, "VVa1");
	/* An error in the expression gives the rule of two forms. */
	plural("uu", 0, "UUa1");
	plural("uu", 1, "UUa0");
	plural("uu", 3, "UUa1");
	plural("ss", 1, "SSa0");
	plural("ss", 3, "SSa1");
	/* n*3 is beyond the two forms except for n=0, which gives the first. */
	plural("rr", 0, "RRa0");
	plural("rr", 1, "RRa0");
	plural("rr", 2, "RRa0");
	/* Precedence: 2 -> 6, 0 -> 1, 5 -> 1+2*3 = 7, others 8-3-2 = 3. */
	plural("tt", 2, "T6");
	plural("tt", 0, "T1");
	plural("tt", 5, "T7");
	plural("tt", 1, "T3");
	plural("tt", 9, "T3");
	/* A message with no plural form in the catalog is not translated. */
	language("xx");
	check_string("singular message with a plural catalog",
		     zed_dgettext("dom", "hello"), "XX-hello");
	language("yy");
	check_string("plural message missing from the catalog",
		     zed_dngettext("dom", "pear", "pears", 3), "pears");
	check_string("plural message missing, n=1",
		     zed_dngettext("dom", "pear", "pears", 1), "pear");
	language(NULL);
}

static void
test_errno(void)
{
	/* "qq" has no catalog, so the open of it fails with ENOENT. */
	language("qq:xx");
	errno = 1234;
	(void)zed_dgettext("dom", "hello");
	test_total++;
	if (errno != 1234) {
		test_failures++;
		printf("FAIL errno changed to %d by a translated message\n",
		       errno);
	}
	/* A language not tried yet, so that the lookup opens a file and fails. */
	language("q2:xx");
	(void)zed_dgettext("dom", "missing");
	test_total++;
	if (errno != 1234) {
		test_failures++;
		printf("FAIL errno changed to %d by an untranslated message\n",
		       errno);
	}
	language(NULL);
}

/*
 * Sets or removes an environment variable.
 */
static void
set_environment(const char *name, const char *value)
{
	if (value == NULL)
		unsetenv(name);
	else
		setenv(name, value, 1);
}

/*
 * Sets NLSPATH to a template list built from printf-style pieces.
 */
static void
nlspath_is(const char *format, ...)
{
	char value[8192];
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(value, sizeof(value), format, arguments);
	va_end(arguments);
	setenv("NLSPATH", value, 1);
}

/*
 * Writes the text of a file that is not a catalog.
 */
static void
write_text(const char *path, const char *text)
{
	FILE *file;

	make_directories(path);
	file = fopen(path, "wb");
	if (file == NULL || fputs(text, file) == EOF || fclose(file) != 0) {
		printf("cannot write %s\n", path);
		exit(2);
	}
}

/*
 * Writes a message catalog of the catopen format with the one message
 * set 1, number 1 to root/relative.
 */
static void
write_cat(const char *relative, const char *text)
{
	char path[1024];
	unsigned char data[256];
	size_t length = strlen(text);
	size_t total = KERN_CATALOG_HEADER_SIZE + KERN_CATALOG_ENTRY_SIZE;
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", root, relative);
	memset(data, 0, sizeof(data));
	memcpy(data, KERN_CATALOG_MAGIC, KERN_CATALOG_MAGIC_SIZE);
	kern_catalog_put32(data + 8, KERN_CATALOG_VERSION);
	kern_catalog_put32(data + 12, KERN_CATALOG_HEADER_SIZE);
	/* One entry, which starts after the header, then the strings. */
	kern_catalog_put32(data + 16, 1);
	kern_catalog_put32(data + 20, KERN_CATALOG_HEADER_SIZE);
	kern_catalog_put32(data + 24, (uint32_t)total);
	kern_catalog_put32(data + 28, 1);
	kern_catalog_put32(data + 32, 1);
	kern_catalog_put32(data + 36, (uint32_t)total);
	kern_catalog_put32(data + 40, (uint32_t)length);
	memcpy(data + total, text, length);
	total += length + 1U;
	make_directories(path);
	file = fopen(path, "wb");
	if (file == NULL || fwrite(data, 1, total, file) != total ||
	    fclose(file) != 0) {
		printf("cannot write %s\n", path);
		exit(2);
	}
}

/*
 * Makes an empty directory below root.
 */
static void
make_empty_directory(const char *relative)
{
	char path[1024];

	snprintf(path, sizeof(path), "%s/%s/x", root, relative);
	make_directories(path);
}

static void
write_nlspath_catalogs(void)
{
	char path[1024];
	static const struct entry nl_cu[] = {
	    ENTRY("", "Plural-Forms: nplurals=2; plural=n != 1;\n"),
	    ENTRY("hello", "NL-hello"),
	    ENTRY("apple\0apples", "NL-apple\0NL-apples"),
	};
	static const struct entry nl_l[] = {ENTRY("hello", "NL-l")};
	static const struct entry nl_c[] = {ENTRY("hello", "NL-c")};
	static const struct entry nl_t[] = {ENTRY("hello", "NL-t")};
	static const struct entry nl_pct[] = {ENTRY("hello", "NL-pct")};
	static const struct entry nl_n[] = {ENTRY("hello", "NL-N")};
	static const struct entry nl_other[] = {ENTRY("only-other", "NL-other")};

	snprintf(path, sizeof(path), "%s/nls/C.UTF-8/dom.mo", root);
	write_catalog_at(path, nl_cu, 3);
	snprintf(path, sizeof(path), "%s/nls/C/dom.mo", root);
	write_catalog_at(path, nl_l, 1);
	snprintf(path, sizeof(path), "%s/nls/UTF-8/dom.mo", root);
	write_catalog_at(path, nl_c, 1);
	snprintf(path, sizeof(path), "%s/nls/xy/dom.mo", root);
	write_catalog_at(path, nl_t, 1);
	snprintf(path, sizeof(path), "%s/nls/%%/dom.mo", root);
	write_catalog_at(path, nl_pct, 1);
	snprintf(path, sizeof(path), "%s/cwd/dom", root);
	write_catalog_at(path, nl_n, 1);
	snprintf(path, sizeof(path), "%s/nls/C.UTF-8/other.mo", root);
	write_catalog_at(path, nl_other, 1);
	snprintf(path, sizeof(path), "%s/bad/dom.mo", root);
	write_text(path, "this is not a message catalog\n");

	write_cat("cat/de_DE.UTF-8@euro/app.cat", "K-L");
	write_cat("cat/de/DE/UTF-8/app.cat", "K-ltc");
	write_cat("cat/C.UTF-8/app.cat", "K-msg");
	write_cat("cat/xy/app.cat", "K-empty");
	write_cat("cat/%x/app.cat", "K-x");
	write_cat("cwd/app", "K-N");
	make_empty_directory("k10/x");
	write_cat("k10evil/app.cat", "K-evil");
	snprintf(path, sizeof(path), "%s/cat/bad.cat", root);
	write_text(path, "this is not a catalog either\n");
	write_cat("def/de_DE.UTF-8@euro/app.cat", "K-def");
	make_empty_directory("k17");
	write_cat("app.cat", "K-up");
	write_cat("cat/de/xy/app.cat", "K-at");
	make_empty_directory("cwd2");
}

/* The directory the process started in, to which a test returns after chdir. */
static int home_directory;

static void
go_to(const char *relative)
{
	char path[1024];

	snprintf(path, sizeof(path), "%s/%s", root, relative);
	if (chdir(path) != 0) {
		printf("cannot chdir to %s\n", path);
		exit(2);
	}
}

static void
go_home(void)
{
	if (fchdir(home_directory) != 0) {
		printf("cannot return to the first directory\n");
		exit(2);
	}
}

static void
test_gettext_nlspath(void)
{
	char long_value[8192];
	char filler[4101];
	void *explicit_locale;

	/* The messages locale is C.UTF-8: %L C.UTF-8, %l C, %t empty, %c UTF-8. */
	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	language(NULL);

	nlspath_is("%s/nls/%%L/%%N.mo", root);
	check_string("n1 NLSPATH comes before the directory of the domain",
		     zed_dgettext("dom", "hello"), "NL-hello");

	language("xx");
	check_string("n2 NLSPATH comes before LANGUAGE",
		     zed_dgettext("dom", "hello"), "NL-hello");
	language(NULL);

	nlspath_is("%s/none/%%N.mo", root);
	check_string("n3 no catalog in NLSPATH goes on to the directory",
		     zed_dgettext("dom", "hello"), "CU-msg");

	nlspath_is("%s/none/%%N.mo:%s/nls/%%l/%%N.mo", root, root);
	check_string("n4 the second template, with %l",
		     zed_dgettext("dom", "hello"), "NL-l");

	nlspath_is("%s/nls/%%c/%%N.mo", root);
	check_string("n5 %c has no dot", zed_dgettext("dom", "hello"),
		     "NL-c");

	nlspath_is("%s/nls/x%%ty/%%N.mo", root);
	check_string("n6 %t is empty here", zed_dgettext("dom", "hello"),
		     "NL-t");

	nlspath_is("%s/nls/%%%%/%%N.mo", root);
	check_string("n7 %% is one percent sign",
		     zed_dgettext("dom", "hello"), "NL-pct");

	go_to("cwd");
	setenv("NLSPATH", ":", 1);
	check_string("n8 an empty template is %N",
		     zed_dgettext("dom", "hello"), "NL-N");
	go_home();

	go_to("cwd");
	nlspath_is("%s/none/x::", root);
	check_string("n9 an empty template between colons is %N",
		     zed_dgettext("dom", "hello"), "NL-N");
	go_home();

	nlspath_is("%s/bad/%%N.mo:%s/nls/%%L/%%N.mo", root, root);
	check_string("n10 a file that is not a catalog is passed over",
		     zed_dgettext("dom", "hello"), "NL-hello");

	nlspath_is("%s/nls/%%L/other.mo", root);
	check_string("n11 a catalog without the message decides: the message",
		     zed_dgettext("dom", "hello"), "hello");

	nlspath_is("%s/nls/%%L/other.mo:%s/nls/%%L/%%N.mo", root, root);
	check_string("n11b the next template is not tried",
		     zed_dgettext("dom", "hello"), "hello");

	nlspath_is("%s/nls/%%L/other.mo", root);
	check_string("n11c a plural picks by n",
		     zed_dngettext("dom", "apple", "apples", 2), "apples");

	nlspath_is("%s/nls/%%L/%%N.mo", root);
	zed_setlocale(CATEGORY_MESSAGES, "C");
	check_string("n12 a C locale is not searched",
		     zed_dgettext("dom", "hello"), "hello");

	explicit_locale = zed_newlocale(MASK_MESSAGES, "C.UTF-8", NULL);
	check_string("n13 %L is the locale given",
		     zed_dcgettext_l("dom", "hello", CATEGORY_MESSAGES,
				     explicit_locale),
		     "NL-hello");

	zed_setlocale(CATEGORY_TIME, "C.UTF-8");
	check_string("n14 %L is the locale of the category",
		     zed_dcgettext("dom", "hello", CATEGORY_TIME),
		     "NL-hello");
	zed_setlocale(CATEGORY_TIME, "C");
	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");

	check_string("n15 a plural uses the expression of the catalog",
		     zed_dngettext("dom", "apple", "apples", 2), "NL-apples");

	test_secure = 1;
	check_string("n16 a process with privileges does not read NLSPATH",
		     zed_dgettext("dom", "hello"), "CU-msg");
	test_secure = 0;

	setenv("NLSPATH", "", 1);
	check_string("n17 an empty NLSPATH is not used",
		     zed_dgettext("dom", "hello"), "CU-msg");

	memset(filler, 'a', sizeof(filler) - 1U);
	filler[sizeof(filler) - 1U] = '\0';
	snprintf(long_value, sizeof(long_value), "%s/%s/%%N.mo:%s/nls/%%L/%%N.mo",
		 root, filler, root);
	setenv("NLSPATH", long_value, 1);
	check_string("n18 a template longer than PATH_MAX is passed over",
		     zed_dgettext("dom", "hello"), "NL-hello");

	nlspath_is("%s/nls/%%L/%%N.mo", root);
	errno = EDOM;
	(void)zed_dgettext("dom", "hello");
	test_total++;
	if (errno != EDOM) {
		test_failures++;
		printf("FAIL n19 errno changed to %d by a lookup in NLSPATH\n",
		       errno);
	}

	unsetenv("NLSPATH");
}

/*
 * Opens a catalog and checks the text of set 1, message 1; "" as the
 * expected text means the open must fail with the given errno.
 */
static void
check_catopen(const char *what, const char *name, int flag,
	      const char *expected, int expected_errno)
{
	void *catalog;
	const char *got;

	errno = 0;
	catalog = zed_catopen(name, flag);
	if (catalog == (void *)(intptr_t)-1) {
		test_total++;
		if (expected[0] != '\0' || errno != expected_errno) {
			test_failures++;
			printf("FAIL %s: catopen failed (errno %d), expected "
			       "\"%s\"\n",
			       what, errno, expected);
		}
		return;
	}
	got = zed_catgets(catalog, 1, 1, "d");
	check_string(what, got, expected);
	zed_catclose(catalog);
}

static void
test_catopen(void)
{
	char path[1024];

	zed_setlocale(CATEGORY_MESSAGES, "C");
	set_environment("LANG", NULL);
	unsetenv("NLSPATH");

	snprintf(path, sizeof(path), "%s/cat/C.UTF-8/app.cat", root);
	check_catopen("c1 a name with a slash is a path", path, 0, "K-msg", 0);

	set_environment("LANG", "de_DE.UTF-8@euro");
	nlspath_is("%s/cat/%%L/%%N.cat", root);
	check_catopen("c2 %L is the whole name", "app", 0, "K-L", 0);

	nlspath_is("%s/cat/%%l/%%t/%%c/%%N.cat", root);
	check_catopen("c3 %l %t %c", "app", 0, "K-ltc", 0);

	zed_setlocale(CATEGORY_MESSAGES, "C.UTF-8");
	nlspath_is("%s/cat/%%L/%%N.cat", root);
	check_catopen("c4 NL_CAT_LOCALE takes LC_MESSAGES", "app",
		      NL_CAT_LOCALE, "K-msg", 0);
	zed_setlocale(CATEGORY_MESSAGES, "C");

	go_to("cwd");
	setenv("NLSPATH", ":", 1);
	check_catopen("c5 an empty template is %N", "app", 0, "K-N", 0);
	go_home();

	nlspath_is("%s/cat/bad.cat:%s/cat/%%L/%%N.cat", root, root);
	check_catopen("c6 a file that is not a catalog is passed over", "app",
		      0, "K-L", 0);

	nlspath_is("%s/cat/%%L/%%N.cat", root);
	test_secure = 1;
	check_catopen("c7 a process with privileges uses the default path",
		      "app", 0, "K-def", 0);
	test_secure = 0;

	go_to("cwd2");
	setenv("NLSPATH", "", 1);
	check_catopen("c8 an empty NLSPATH is %N, then the default path",
		      "app", 0, "K-def", 0);
	go_home();

	go_to("cwd");
	setenv("NLSPATH", "", 1);
	check_catopen("c8b the %N of an empty NLSPATH comes first", "app", 0,
		      "K-N", 0);
	go_home();

	set_environment("LANG", NULL);
	nlspath_is("%s/cat/x%%Ly/%%N.cat", root);
	check_catopen("c9 an undefined %L is empty", "app", 0, "K-empty", 0);

	set_environment("LANG", "x/../../k10evil");
	nlspath_is("%s/k10/%%L/%%N.cat", root);
	check_catopen("c10 a locale with a slash is undefined", "app", 0, "",
		      ZED_ENOENT);

	set_environment("LANG", "de_DE.UTF-8@euro");
	nlspath_is("%s/cat/%%x/%%N.cat", root);
	check_catopen("c11 an unknown conversion is copied", "app", 0, "K-x",
		      0);

	set_environment("LANG", NULL);
	unsetenv("NLSPATH");
	check_catopen("c12 an empty name", "", 0, "", ZED_ENOENT);

	set_environment("LANG", "de_DE.UTF-8@euro");
	nlspath_is("%s/none/%%N.cat", root);
	check_catopen("c13 no catalog in NLSPATH goes on to the default path",
		      "app", 0, "K-def", 0);

	unsetenv("NLSPATH");
	check_catopen("c14 no NLSPATH: the default path", "app", 0, "K-def",
		      0);

	set_environment("LANG", "zz");
	check_catopen("c15 neither has it", "app", 0, "", ZED_ENOENT);

	set_environment("LANG", "..");
	nlspath_is("%s/k17/%%L/%%N.cat", root);
	check_catopen("c16 a locale with no language is undefined", "app", 0,
		      "", ZED_ENOENT);

	set_environment("LANG", "de@x.y");
	nlspath_is("%s/cat/%%l/x%%cy/%%N.cat", root);
	check_catopen("c17 a dot behind the at sign is not a codeset", "app",
		      0, "K-at", 0);

	set_environment("LANG", NULL);
	unsetenv("NLSPATH");
}

int
main(int argc, char **argv)
{
	char resolved[PATH_MAX];
	int nlspath_mode;
	int missing_mode;

	if (argc < 2) {
		printf("usage: %s WORKDIR [nlspath]\n", argv[0]);
		return 2;
	}
	nlspath_mode = argc >= 3 && strcmp(argv[2], "nlspath") == 0;
	missing_mode = argc >= 3 && strcmp(argv[2], "missing") == 0;
	if (realpath(argv[1], resolved) == NULL) {
		/* The directory does not exist yet; make it, then resolve. */
		make_directories(argv[1]);
		mkdir(argv[1], 0755);
		if (realpath(argv[1], resolved) == NULL) {
			printf("cannot resolve %s\n", argv[1]);
			return 2;
		}
	}
	root = resolved;
	home_directory = open(".", O_RDONLY | O_DIRECTORY);
	if (home_directory < 0)
		return 2;
	unsetenv("LANGUAGE");
	unsetenv("NLSPATH");
	if (missing_mode) {
		test_missing_catalog();
		printf("libc-gettext-host-test: %u checks, %u failed\n",
		       test_total, test_failures);
		return test_failures == 0 ? 0 : 1;
	}
	write_catalogs();
	zed_bindtextdomain("dom", root);
	if (nlspath_mode) {
		write_nlspath_catalogs();
		test_gettext_nlspath();
		test_catopen();
	} else {
		test_c_locale();
		test_categories();
		zed_setlocale(CATEGORY_TIME, "C");
		test_language_list();
		test_directory();
		test_plural();
		test_errno();
	}
	printf("libc-gettext-host-test: %u checks, %u failed\n", test_total,
	       test_failures);
	printf("libc-gettext-host-test: %s\n",
	       test_failures == 0 ? "PASS" : "FAIL");
	return test_failures == 0 ? 0 : 1;
}
