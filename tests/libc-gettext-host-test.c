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
 * It is built by tests/libc-gettext-host-test.sh, which gives the names the
 * library defines a zed_ prefix.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

#define GLOBAL_LOCALE ((void *)(intptr_t)-1)

int *
__libc_errno_location(void)
{
	return &errno;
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
 * Writes a little endian message catalog to root/locale/category/domain.mo.
 */
static void
write_catalog(const char *locale, const char *category, const char *domain,
	      const struct entry *entries, unsigned count)
{
	char path[1024];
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
	snprintf(path, sizeof(path), "%s/%s/%s/%s.mo", root, locale, category,
		 domain);
	make_directories(path);
	file = fopen(path, "wb");
	if (file == NULL || fwrite(data, 1, size, file) != size ||
	    fclose(file) != 0) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	free(data);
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
	(void)zed_dgettext("dom", "missing");
	test_total++;
	if (errno != 1234) {
		test_failures++;
		printf("FAIL errno changed to %d by an untranslated message\n",
		       errno);
	}
	language(NULL);
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		printf("usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	root = argv[1];
	unsetenv("LANGUAGE");
	write_catalogs();
	zed_bindtextdomain("dom", root);
	test_c_locale();
	test_categories();
	zed_setlocale(CATEGORY_TIME, "C");
	test_language_list();
	test_directory();
	test_plural();
	test_errno();
	printf("libc-gettext-host-test: %u checks, %u failed\n", test_total,
	       test_failures);
	printf("libc-gettext-host-test: %s\n",
	       test_failures == 0 ? "PASS" : "FAIL");
	return test_failures == 0 ? 0 : 1;
}
