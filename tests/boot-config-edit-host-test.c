/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot configuration editor
 * (bootloader/common/boot-config-edit.c), linked with the loader's two
 * parsers as they are built.
 *
 * Expected texts and values are written out by hand from the rules of the
 * editor and the grammar of zedbsd.cfg, not taken from what the code
 * answers.  Where the answer of the check is compared with the loader's own
 * two steps, those steps are called directly.  After every edit the lines
 * the edit does not name are compared byte for byte with what they were.
 *
 * tests/boot-config-edit-host-test.sh builds and runs it.  The last line is
 * "PASS" or "FAIL".
 */

#include "../bootloader/common/boot-config-edit.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The serial of the volume the parser is given. */
#define VOLUME_UUID "1234-ABCD"

/* The partition and swap selectors of the examples. */
#define ROOT_GUID "PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90"
#define SWAP_GUID "PARTUUID=11111111-2222-4333-8444-555555555555"

/* A partition configuration and the same after an image was chosen. */
#define PARTITION_CFG \
	"kernel=rootpart:/boot/vmunix\n" \
	"rootpart=" ROOT_GUID "\n" \
	"swap0=" SWAP_GUID "\n" \
	"login=graphical\n"
#define IMAGE_CFG \
	"menu.kernel=rootpart:/boot/vmunix\n" \
	"menu.rootpart=" ROOT_GUID "\n" \
	"menu.swap0=" SWAP_GUID "\n" \
	"login=graphical\n" \
	"kernel=vmunix-35\n" \
	"overlay-root=boot0:rootfs-35.img\n" \
	"overlay-data=boot0:data.img\n"

/* The random group's shape. */
#define RANDOM_ROUNDS 2000
#define RANDOM_SEED 0x5eed1234U

/* A line of a text, as the test's own reading finds it. */
struct test_line {
	const unsigned char *text;
	size_t length;
	size_t ending;
};

/* How many checks failed and ran. */
static int failures;
static int checks;

/* The state of the random group's generator. */
static uint32_t random_state;

/* The room the checks use. */
static struct zbl_config_workspace workspace;

static void expect(int condition, const char *what);
static void load(struct zbl_config *config, const char *text);
static void expect_config(const char *what, const struct zbl_config *config, const char *wanted);
static void expect_unchanged(const char *what, const struct zbl_config *config, const struct zbl_config *before);
static void expect_get(const char *what, const struct zbl_config *config, const char *name, unsigned index, const char *wanted);
static void expect_passes(const char *what, const struct zbl_config *config);
static int line_next(const unsigned char *text, size_t size, size_t *position, struct test_line *line);
static int line_named(const struct test_line *line, const char *const *names);
static int other_lines_same(const struct zbl_config *before, const struct zbl_config *after, const char *const *names);
static int within_bounds(const struct zbl_config *config);
static void fill(char *text, size_t total);
static void test_examples(void);
static void edit_case(const char *what, const char *text, const char *name, const char *value, const char *wanted);
static void test_edits(void);
static void test_refused_bytes(void);
static void test_line_limits(void);
static void test_size_limits(void);
static void test_conversion_limits(void);
static void convert_case(const char *what, const char *text, const char *system, const char *kernel, const char *rootpart, enum zbl_config_result wanted_result, const char *wanted);
static void test_conversions(void);
static void test_bad_names(void);
static void check_against_parsers(const char *what, const char *text, const char *reason, unsigned line);
static void test_check_table(void);
static void menu_case(const char *what, const char *text, enum zbl_config_use use, const char *reason, unsigned line);
static void test_check_menu_lines(void);
static void test_check_results(void);
static void boot0_case(const char *text, const char *partuuid, int wanted);
static void test_boot0(void);
static void test_small_readers(void);
static uint32_t random_number(uint32_t bound);
static void random_value(char *value, size_t capacity);
static void random_file(struct zbl_config *config);
static void test_random(void);

int
main(void)
{
	test_examples();
	test_edits();
	test_refused_bytes();
	test_line_limits();
	test_size_limits();
	test_conversion_limits();
	test_conversions();
	test_bad_names();
	test_check_table();
	test_check_menu_lines();
	test_check_results();
	test_boot0();
	test_small_readers();
	test_random();
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports a failure. */
static void
expect(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Loads a text that must be accepted. */
static void
load(struct zbl_config *config, const char *text)
{
	enum zbl_config_result result;

	memset(config, 0, sizeof(*config));
	result = zbl_config_load(config, text, strlen(text));
	expect(result == ZBL_CONFIG_OK, "load");
}

/* Compares a configuration's bytes with a text. */
static void
expect_config(const char *what, const struct zbl_config *config, const char *wanted)
{
	int same;

	same = config->size == strlen(wanted) &&
	    memcmp(config->text, wanted, config->size) == 0;
	if (!same)
		printf("  %s: got \"%.*s\" wanted \"%s\"\n", what, (int)config->size, (const char *)config->text, wanted);
	expect(same, what);
}

/* Checks that a refused edit left the configuration as it was. */
static void
expect_unchanged(const char *what, const struct zbl_config *config, const struct zbl_config *before)
{
	expect(config->size == before->size && memcmp(config->text, before->text, before->size) == 0, what);
}

/* Compares the value a name's index-th line gives; NULL means there is none. */
static void
expect_get(const char *what, const struct zbl_config *config, const char *name, unsigned index, const char *wanted)
{
	const char *value;
	size_t length;

	value = NULL;
	length = zbl_config_get(config, name, index, &value);
	if (wanted == NULL) {
		expect(length == 0U, what);
		return;
	}
	expect(length == strlen(wanted) && value != NULL && memcmp(value, wanted, length) == 0, what);
}

/* Checks that the loader takes a configuration both as it is and without menu. lines. */
static void
expect_passes(const char *what, const struct zbl_config *config)
{
	struct zbl_config_report report;
	int usable;

	usable = zbl_config_check(config->text, config->size, ZBL_CONFIG_FOR_SAVE, VOLUME_UUID, &workspace, &report);
	if (!usable)
		printf("  %s: %s line %u\n", what, report.reason, report.line);
	expect(usable, what);
}

/* Reads the test's next line of a text. */
static int
line_next(const unsigned char *text, size_t size, size_t *position, struct test_line *line)
{
	size_t end;

	if (*position >= size)
		return 0;
	end = *position;
	while (end < size && text[end] != '\n')
		end++;
	line->text = text + *position;
	line->length = end - *position;
	line->ending = 0U;
	if (end < size) {
		line->ending = 1U;
		if (line->length != 0U && text[end - 1U] == '\r') {
			line->length--;
			line->ending = 2U;
		}
	}
	*position += line->length + line->ending;
	return 1;
}

/* Reports whether a line's name is one of the names (a NULL-terminated list). */
static int
line_named(const struct test_line *line, const char *const *names)
{
	size_t length;
	unsigned index;

	for (index = 0U; names[index] != NULL; index++) {
		length = strlen(names[index]);
		if (line->length > length &&
		    memcmp(line->text, names[index], length) == 0 &&
		    line->text[length] == '=')
			return 1;
	}
	return 0;
}

/*
 * Reports whether the lines that do not have one of the names are the same
 * bytes in the same order.  A last line without an ending may gain one.
 */
static int
other_lines_same(const struct zbl_config *before, const struct zbl_config *after, const char *const *names)
{
	struct test_line old_line;
	struct test_line new_line;
	size_t old_at;
	size_t new_at;
	int old_more;
	int new_more;

	old_at = 0U;
	new_at = 0U;
	for (;;) {
		do {
			old_more = line_next(before->text, before->size, &old_at, &old_line);
		} while (old_more && line_named(&old_line, names));
		do {
			new_more = line_next(after->text, after->size, &new_at, &new_line);
		} while (new_more && line_named(&new_line, names));
		if (!old_more || !new_more)
			break;
		if (old_line.length != new_line.length ||
		    memcmp(old_line.text, new_line.text, old_line.length) != 0)
			return 0;
		if (old_line.ending != 0U && old_line.ending != new_line.ending)
			return 0;
	}
	return !old_more && !new_more;
}

/* Reports whether a configuration is within the file's three bounds. */
static int
within_bounds(const struct zbl_config *config)
{
	struct test_line line;
	size_t position;
	unsigned count;

	if (config->size > 4096U)
		return 0;
	position = 0U;
	count = 0U;
	while (line_next(config->text, config->size, &position, &line)) {
		count++;
		if (line.length > 511U)
			return 0;
	}
	return count <= 64U;
}

/* Appends "f=vvv...\n" lines of exactly total bytes (at least 4) to a text. */
static void
fill(char *text, size_t total)
{
	size_t length;
	size_t at;
	size_t index;

	at = strlen(text);
	while (total != 0U) {
		length = total;
		if (total > 400U)
			length = 200U;
		else if (total > 204U)
			length = total - 100U;
		text[at] = 'f';
		text[at + 1U] = '=';
		for (index = 2U; index + 1U < length; index++)
			text[at + index] = 'v';
		text[at + length - 1U] = '\n';
		at += length;
		total -= length;
	}
	text[at] = '\0';
}

/* Group a: the examples, byte for byte, and back. */
static void
test_examples(void)
{
	struct zbl_config config;
	struct zbl_config scratch;
	enum zbl_config_result result;

	load(&config, PARTITION_CFG);
	expect(!zbl_config_uses_image(&config), "example: partition");
	expect_passes("example: partition passes", &config);
	result = zbl_config_choose_image(&config, &scratch, "rootfs-35.img", "data.img", "vmunix-35");
	expect(result == ZBL_CONFIG_OK, "example: image result");
	expect_config("example: image", &config, IMAGE_CFG);
	expect(zbl_config_uses_image(&config), "example: image configuration");
	expect_passes("example: image passes", &config);
	result = zbl_config_choose_partition(&config, &scratch, NULL);
	expect(result == ZBL_CONFIG_OK, "example: back result");
	expect_config("example: back", &config, PARTITION_CFG);

	/* A file with CRLF endings comes back with them. */
	load(&config, "kernel=rootpart:/boot/vmunix\r\nrootpart=" ROOT_GUID "\r\n\r\nlogin=graphical\r\n");
	result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", "vmunix");
	expect(result == ZBL_CONFIG_OK, "CRLF: image result");
	expect_config("CRLF: image", &config,
	    "menu.kernel=rootpart:/boot/vmunix\r\nmenu.rootpart=" ROOT_GUID "\r\n\r\nlogin=graphical\r\n"
	    "kernel=vmunix\r\noverlay-root=boot0:r.img\r\noverlay-data=boot0:d.img\r\n");
	result = zbl_config_choose_partition(&config, &scratch, NULL);
	expect(result == ZBL_CONFIG_OK, "CRLF: back result");
	expect_config("CRLF: back", &config, "kernel=rootpart:/boot/vmunix\r\nrootpart=" ROOT_GUID "\r\n\r\nlogin=graphical\r\n");
}

/* One set on a text, its expected result and the lines it may not touch. */
static void
edit_case(const char *what, const char *text, const char *name, const char *value, const char *wanted)
{
	struct zbl_config config;
	struct zbl_config before;
	const char *names[2];
	enum zbl_config_result result;

	load(&config, text);
	before = config;
	names[0] = name;
	names[1] = NULL;
	if (value != NULL) {
		result = zbl_config_set(&config, name, value);
		expect(result == ZBL_CONFIG_OK, what);
	} else {
		zbl_config_unset(&config, name);
	}
	expect_config(what, &config, wanted);
	expect(other_lines_same(&before, &config, names), what);
}

/* Group b: the table of single edits. */
static void
test_edits(void)
{
	struct zbl_config config;

	edit_case("set LF", "a=1\nb=2\n", "a", "3", "a=3\nb=2\n");
	edit_case("set CRLF longer", "a=1\r\nb=2\r\n", "b", "longer", "a=1\r\nb=longer\r\n");
	edit_case("set shorter", "a=123456\nb=2\n", "a", "1", "a=1\nb=2\n");
	edit_case("set last without ending", "a=1\nb=2", "b", "3", "a=1\nb=3");
	edit_case("append after no ending", "a=1\nb=2", "c", "4", "a=1\nb=2\nc=4\n");
	edit_case("append CRLF after no ending", "a=1\r\nb=2", "c", "4", "a=1\r\nb=2\r\nc=4\r\n");
	edit_case("append takes the first line's ending", "a=1\nb=2\r\n", "c", "4", "a=1\nb=2\r\nc=4\n");
	edit_case("append CRLF by the first line", "a=1\r\nb=2\n", "c", "4", "a=1\r\nb=2\nc=4\r\n");
	edit_case("append to a single unterminated line", "a=1", "b", "2", "a=1\nb=2\n");
	edit_case("set on empty", "", "a", "1", "a=1\n");
	edit_case("blank lines kept", "a=1\n\nb=2\n\n", "b", "3", "a=1\n\nb=3\n\n");
	edit_case("blank lines kept on append", "a=1\n\nb=2\n\n", "c", "4", "a=1\n\nb=2\n\nc=4\n");
	edit_case("set three of a name", "x=1\na=1\nx=2\nx=3\nb=1\n", "x", "9", "x=9\na=1\nb=1\n");
	edit_case("set keeps the first's ending", "x=1\r\nx=2\ny=3\n", "x", "9", "x=9\r\ny=3\n");
	edit_case("set removes a last unterminated dup", "x=1\ny=2\nx=3", "x", "9", "x=9\ny=2\n");
	edit_case("unset three of a name", "x=1\na=1\nx=2\nx=3\nb=1\n", "x", NULL, "a=1\nb=1\n");
	edit_case("unset the only line", "x=1\n", "x", NULL, "");
	edit_case("unset an absent name", "a=1\n\n", "x", NULL, "a=1\n\n");
	edit_case("unset CRLF", "a=1\r\nx=2\r\nb=3\r\n", "x", NULL, "a=1\r\nb=3\r\n");
	edit_case("name is a head of another", "swap01=a\nswap0=b\n", "swap0", "c", "swap01=a\nswap0=c\n");
	edit_case("a longer name is another", "kmsg.debug=x\n", "kmsg", "console", "kmsg.debug=x\nkmsg=console\n");
	edit_case("unset leaves the longer name", "kmsg.debug=x\nkmsg=y\n", "kmsg", NULL, "kmsg.debug=x\n");
	edit_case("value with =", "menu.option=kmsg=console\n", "menu.option", "a=b=c", "menu.option=a=b=c\n");
	edit_case("unknown lines stay", "zzz\n=v\nq=1\n", "q", "2", "zzz\n=v\nq=2\n");

	load(&config, "menu.option=kmsg=console\nmenu.option=\nmenu.option=a=b\r\nlast=v");
	expect_get("get first", &config, "menu.option", 0U, "kmsg=console");
	expect_get("get second, empty skipped, CR excluded", &config, "menu.option", 1U, "a=b");
	expect_get("get third", &config, "menu.option", 2U, NULL);
	expect_get("get a name with = in it", &config, "menu.option=kmsg", 0U, NULL);
	expect_get("get unterminated", &config, "last", 0U, "v");
	expect_get("get absent", &config, "las", 0U, NULL);
}

/* The bytes a name or a value may not hold. */
static void
test_refused_bytes(void)
{
	static const char *const bad_values[] = {
		"", "x y", "a#", "a;", "a\"", "a'", "a\\", "a\t", "a\r", "a\n", "\x7f", "\x80",
	};
	static const char *const bad_names[] = {
		"", "a=b", "a b", "a#", "a;", "a\"", "a'", "a\\", "a\n", "\x7f",
	};
	struct zbl_config config;
	struct zbl_config before;
	enum zbl_config_result result;
	unsigned index;

	load(&config, "a=1\n");
	before = config;
	for (index = 0U; index < sizeof(bad_values) / sizeof(bad_values[0]); index++) {
		result = zbl_config_set(&config, "a", bad_values[index]);
		expect(result == ZBL_CONFIG_BAD_VALUE, "a bad value is refused");
		expect_unchanged("a bad value changes nothing", &config, &before);
	}
	for (index = 0U; index < sizeof(bad_names) / sizeof(bad_names[0]); index++) {
		result = zbl_config_set(&config, bad_names[index], "1");
		expect(result == ZBL_CONFIG_BAD_NAME, "a bad name is refused");
		expect_unchanged("a bad name changes nothing", &config, &before);
	}
}

/* Group c: the bounds on lines. */
static void
test_line_limits(void)
{
	struct zbl_config config;
	struct zbl_config before;
	char text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	char value[600];
	enum zbl_config_result result;
	int index;
	size_t at;

	/* A line of 511 bytes passes and one of 512 does not, set or appended. */
	memset(value, 'v', sizeof(value));
	value[509] = '\0';
	load(&config, "n=1\n");
	result = zbl_config_set(&config, "n", value);
	expect(result == ZBL_CONFIG_OK, "line of 511: set");
	expect(config.size == 512U, "line of 511: size");
	load(&config, "");
	result = zbl_config_set(&config, "n", value);
	expect(result == ZBL_CONFIG_OK, "line of 511: append");
	value[509] = 'v';
	value[510] = '\0';
	load(&config, "n=1\n");
	before = config;
	result = zbl_config_set(&config, "n", value);
	expect(result == ZBL_CONFIG_LINE_TOO_LONG, "line of 512: set");
	expect_unchanged("line of 512: unchanged", &config, &before);
	result = zbl_config_set(&config, "m", value);
	expect(result == ZBL_CONFIG_LINE_TOO_LONG, "line of 512: append");
	expect_unchanged("line of 512: append unchanged", &config, &before);

	/* A result that keeps a longer line is refused; replacing that line passes. */
	strcpy(text, "long=");
	memset(text + 5, 'v', 507);
	strcpy(text + 512, "\na=1\n");
	load(&config, text);
	before = config;
	result = zbl_config_set(&config, "a", "2");
	expect(result == ZBL_CONFIG_LINE_TOO_LONG, "kept long line");
	expect_unchanged("kept long line: unchanged", &config, &before);
	result = zbl_config_set(&config, "long", "2");
	expect(result == ZBL_CONFIG_OK, "replaced long line");
	expect_config("replaced long line: text", &config, "long=2\na=1\n");

	/* 64 lines pass and a 65th is refused. */
	at = 0U;
	for (index = 0; index < 63; index++)
		at += (size_t)sprintf(text + at, "k%d=v\n", index);
	load(&config, text);
	result = zbl_config_set(&config, "new", "1");
	expect(result == ZBL_CONFIG_OK, "64th line");
	before = config;
	result = zbl_config_set(&config, "newer", "1");
	expect(result == ZBL_CONFIG_TOO_MANY_LINES, "65th line");
	expect_unchanged("65th line: unchanged", &config, &before);
	result = zbl_config_set(&config, "k0", "w");
	expect(result == ZBL_CONFIG_OK, "set in a file of 64 lines");

	/* A file of 65 lines passes only when the edit brings it to 64. */
	at = 0U;
	for (index = 0; index < 65; index++)
		at += (size_t)sprintf(text + at, "k%d=v\n", index);
	load(&config, text);
	before = config;
	result = zbl_config_set(&config, "k0", "w");
	expect(result == ZBL_CONFIG_TOO_MANY_LINES, "65 lines stay 65");
	expect_unchanged("65 lines: unchanged", &config, &before);
	zbl_config_unset(&config, "k64");
	result = zbl_config_set(&config, "k0", "w");
	expect(result == ZBL_CONFIG_OK, "64 lines after unset");
	strcpy(text + at, "k0=z\n");
	load(&config, text + strlen("k0=v\n"));
	result = zbl_config_set(&config, "k0", "w");
	expect(result == ZBL_CONFIG_TOO_MANY_LINES, "one k0 of 65 lines");
	at = 0U;
	for (index = 0; index < 64; index++)
		at += (size_t)sprintf(text + at, "k%d=v\n", index);
	strcpy(text + at, "k0=z\n");
	load(&config, text);
	result = zbl_config_set(&config, "k0", "w");
	expect(result == ZBL_CONFIG_OK, "65 lines with a duplicate become 64");
	expect(within_bounds(&config), "65 lines with a duplicate: bounds");
}

/* Group c: the bound of 4,096 bytes. */
static void
test_size_limits(void)
{
	static char big[ZBL_KERN_CONFIG_FILE_MAX + 2];
	struct zbl_config config;
	struct zbl_config before;
	char value[64];
	enum zbl_config_result result;

	/* Loading takes 4,096 bytes and refuses 4,097. */
	big[0] = '\0';
	fill(big, 4096U);
	load(&config, big);
	expect(config.size == 4096U, "load 4096");
	before = config;
	big[4096] = 'x';
	result = zbl_config_load(&config, big, 4097U);
	expect(result == ZBL_CONFIG_FILE_TOO_LONG, "load 4097");
	expect_unchanged("load 4097: unchanged", &config, &before);

	/* Appending up to 4,096 bytes. */
	memset(value, 'v', sizeof(value));
	big[0] = '\0';
	fill(big, 4080U);
	load(&config, big);
	value[14] = '\0';
	before = config;
	result = zbl_config_set(&config, "a", value);
	expect(result == ZBL_CONFIG_FILE_TOO_LONG, "append to 4097");
	expect_unchanged("append to 4097: unchanged", &config, &before);
	value[13] = '\0';
	result = zbl_config_set(&config, "a", value);
	expect(result == ZBL_CONFIG_OK, "append to 4096");
	expect(config.size == 4096U, "append to 4096: size");

	/* Replacing up to 4,096 bytes. */
	strcpy(big, "a=1\n");
	fill(big, 4080U);
	load(&config, big);
	before = config;
	value[13] = 'v';
	value[14] = '\0';
	result = zbl_config_set(&config, "a", value);
	expect(result == ZBL_CONFIG_FILE_TOO_LONG, "replace to 4097");
	expect_unchanged("replace to 4097: unchanged", &config, &before);
	value[13] = '\0';
	result = zbl_config_set(&config, "a", value);
	expect(result == ZBL_CONFIG_OK, "replace to 4096");
	expect(config.size == 4096U, "replace to 4096: size");

	/* The room a removed duplicate leaves counts. */
	strcpy(big, "x=1\nx=22222222222222222222\n");
	fill(big, 4096U - 27U);
	load(&config, big);
	before = config;
	memset(value, 'v', sizeof(value));
	value[25] = '\0';
	result = zbl_config_set(&config, "x", value);
	expect(result == ZBL_CONFIG_FILE_TOO_LONG, "with a duplicate to 4097");
	expect_unchanged("with a duplicate to 4097: unchanged", &config, &before);
	value[24] = '\0';
	result = zbl_config_set(&config, "x", value);
	expect(result == ZBL_CONFIG_OK, "with a duplicate to 4096");
	expect(config.size == 4096U, "with a duplicate to 4096: size");
}

/* Group c: a conversion that passes a bound part way leaves the text as it was. */
static void
test_conversion_limits(void)
{
	static char text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	struct zbl_config config;
	struct zbl_config before;
	struct zbl_config scratch;
	enum zbl_config_result result;
	size_t fixed;
	size_t at;
	int lines;
	int index;

	/* The last added line, overlay-data=, is the one over 64 lines. */
	for (lines = 61; lines <= 62; lines++) {
		at = (size_t)sprintf(text, "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\n");
		for (index = 2; index < lines; index++)
			at += (size_t)sprintf(text + at, "k%d=v\n", index);
		load(&config, text);
		before = config;
		result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", "vmunix");
		if (lines == 61) {
			expect(result == ZBL_CONFIG_OK, "conversion to 64 lines");
			expect(within_bounds(&config), "conversion to 64 lines: bounds");
		} else {
			expect(result == ZBL_CONFIG_TOO_MANY_LINES, "conversion to 65 lines");
			expect_unchanged("conversion to 65 lines: unchanged", &config, &before);
		}
	}

	/* The same at 4,096 bytes; the fixed part is the result without the filler. */
	fixed = strlen("menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\n"
	    "kernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");
	for (index = 0; index <= 1; index++) {
		strcpy(text, "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\n");
		fill(text, 4096U + (size_t)index - fixed);
		load(&config, text);
		before = config;
		result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", "vmunix");
		if (index == 0) {
			expect(result == ZBL_CONFIG_OK, "conversion to 4096 bytes");
			expect(config.size == 4096U, "conversion to 4096 bytes: size");
		} else {
			expect(result == ZBL_CONFIG_FILE_TOO_LONG, "conversion to 4097 bytes");
			expect_unchanged("conversion to 4097 bytes: unchanged", &config, &before);
		}
	}

	/* A renamed line over 511 bytes is refused. */
	strcpy(text, "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\nlogo=rootpart:/");
	at = strlen(text);
	memset(text + at, 'v', 511 - strlen("logo=rootpart:/"));
	at += 511 - strlen("logo=rootpart:/");
	strcpy(text + at, "\n");
	load(&config, text);
	before = config;
	result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", "vmunix");
	expect(result == ZBL_CONFIG_LINE_TOO_LONG, "conversion renames past 511");
	expect_unchanged("conversion renames past 511: unchanged", &config, &before);
}

/* Converts one text and compares; image arguments, or a partition when system is NULL. */
static void
convert_case(const char *what, const char *text, const char *system, const char *kernel, const char *rootpart, enum zbl_config_result wanted_result, const char *wanted)
{
	static const char *const touched[] = {
		"kernel", "rootpart", "swap0", "swap1", "swap2", "swap3", "logo", "overlay-root", "overlay-data",
		"menu.kernel", "menu.rootpart", "menu.swap0", "menu.swap1", "menu.swap2", "menu.swap3", "menu.logo", NULL,
	};
	struct zbl_config config;
	struct zbl_config before;
	struct zbl_config scratch;
	enum zbl_config_result result;

	load(&config, text);
	before = config;
	if (system != NULL)
		result = zbl_config_choose_image(&config, &scratch, system, "d.img", kernel);
	else
		result = zbl_config_choose_partition(&config, &scratch, rootpart);
	if (result != wanted_result)
		printf("  %s: got %s wanted %s\n", what, zbl_config_result_name(result), zbl_config_result_name(wanted_result));
	expect(result == wanted_result, what);
	if (wanted_result != ZBL_CONFIG_OK) {
		expect_unchanged(what, &config, &before);
		return;
	}
	expect_config(what, &config, wanted);
	expect(other_lines_same(&before, &config, touched), what);
	expect_passes(what, &config);
}

/* Group d: the conversions. */
static void
test_conversions(void)
{
	struct zbl_config config;
	struct zbl_config scratch;
	enum zbl_config_result result;
	const char *back;

	/* Image to another image: the menu. lines stay. */
	convert_case("image to image", IMAGE_CFG, "rootfs-36.img", "vmunix-36", NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nmenu.swap0=" SWAP_GUID "\nlogin=graphical\n"
	    "kernel=vmunix-36\noverlay-root=boot0:rootfs-36.img\noverlay-data=boot0:d.img\n");
	convert_case("image to image, no kernel", IMAGE_CFG, "rootfs-36.img", NULL, NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nmenu.swap0=" SWAP_GUID "\nlogin=graphical\n"
	    "kernel=vmunix-35\noverlay-root=boot0:rootfs-36.img\noverlay-data=boot0:d.img\n");

	/* A partition to another partition only sets rootpart=; without one nothing happens. */
	convert_case("partition to partition", PARTITION_CFG, NULL, NULL, SWAP_GUID, ZBL_CONFIG_OK,
	    "kernel=rootpart:/boot/vmunix\nrootpart=" SWAP_GUID "\nswap0=" SWAP_GUID "\nlogin=graphical\n");
	convert_case("partition, nothing given", PARTITION_CFG, NULL, NULL, NULL, ZBL_CONFIG_OK, PARTITION_CFG);

	/* Back to a partition with another partition chosen. */
	convert_case("back with another partition", IMAGE_CFG, NULL, NULL, SWAP_GUID, ZBL_CONFIG_OK,
	    "kernel=rootpart:/boot/vmunix\nrootpart=" SWAP_GUID "\nswap0=" SWAP_GUID "\nlogin=graphical\n");

	/* An image configuration written by hand, without menu. lines. */
	convert_case("hand image to partition", "kernel=vmunix\noverlay-root=boot0:a.img\noverlay-data=boot0:b.img\n",
	    NULL, NULL, ROOT_GUID, ZBL_CONFIG_OK, "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\n");
	convert_case("hand image without a partition", "kernel=vmunix\noverlay-root=boot0:a.img\noverlay-data=boot0:b.img\n",
	    NULL, NULL, NULL, ZBL_CONFIG_NO_PARTITION, NULL);
	convert_case("hand image with no kernel line", "overlay-root=boot0:a.img\n",
	    NULL, NULL, ROOT_GUID, ZBL_CONFIG_OK, "rootpart=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix\n");

	/* Swaps: a selector is set aside, a file stays. */
	convert_case("swaps set aside",
	    "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\nswap0=boot0:swapfile\nswap1=UUID=abcd\nswap2=swapfile\nswap3=/dev/sda3\n",
	    "r.img", "vmunix", NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nswap0=boot0:swapfile\nmenu.swap1=UUID=abcd\nswap2=swapfile\nmenu.swap3=/dev/sda3\n"
	    "kernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");
	convert_case("labelled swaps set aside",
	    "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\nswap1=LABEL=s\nswap2=PARTLABEL=t\n",
	    "r.img", "vmunix", NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nmenu.swap1=LABEL=s\nmenu.swap2=PARTLABEL=t\n"
	    "kernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");
	convert_case("a set aside swap whose place is taken",
	    "menu.rootpart=" ROOT_GUID "\nmenu.swap0=" SWAP_GUID "\nswap0=boot0:swapfile\nkernel=vmunix\noverlay-root=boot0:a\noverlay-data=boot0:b\n",
	    NULL, NULL, NULL, ZBL_CONFIG_OK, "rootpart=" ROOT_GUID "\nswap0=boot0:swapfile\nkernel=rootpart:/boot/vmunix\n");

	/* A repeated rootpart= is wholly set aside; only the first is remembered. */
	convert_case("repeated rootpart",
	    "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\nrootpart=" SWAP_GUID "\n",
	    "r.img", "vmunix", NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nkernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");

	/* A stale menu.rootpart= is replaced by the one being set aside. */
	convert_case("stale menu line",
	    "menu.rootpart=" SWAP_GUID "\nkernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\n",
	    "r.img", "vmunix", NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nkernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");

	/* A logo on the FAT volume stays; one on the root is set aside and restored. */
	convert_case("FAT logo", "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\nlogo=boot.png\n",
	    "r.img", "vmunix", NULL, ZBL_CONFIG_OK,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nlogo=boot.png\nkernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");
	back = "kernel=rootpart:/boot/vmunix\nrootpart=" ROOT_GUID "\nlogo=rootpart:/boot/logo.png\n";
	load(&config, back);
	result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", "vmunix");
	expect(result == ZBL_CONFIG_OK, "root logo: image");
	expect_config("root logo: image text", &config,
	    "menu.kernel=rootpart:/boot/vmunix\nmenu.rootpart=" ROOT_GUID "\nmenu.logo=rootpart:/boot/logo.png\nkernel=vmunix\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");
	result = zbl_config_set(&config, "logo", "other.png");
	expect(result == ZBL_CONFIG_OK, "root logo: another logo");
	result = zbl_config_choose_partition(&config, &scratch, NULL);
	expect(result == ZBL_CONFIG_OK, "root logo: back");
	expect_config("root logo: back text", &config, back);

	/* Without a kernel on the FAT volume an image cannot be chosen from the root's kernel. */
	convert_case("needs a kernel", PARTITION_CFG, "r.img", NULL, NULL, ZBL_CONFIG_NEEDS_KERNEL, NULL);
	convert_case("FAT kernel, none given", "kernel=vmunix\nrootpart=" ROOT_GUID "\n", "r.img", NULL, NULL, ZBL_CONFIG_OK,
	    "kernel=vmunix\nmenu.rootpart=" ROOT_GUID "\noverlay-root=boot0:r.img\noverlay-data=boot0:d.img\n");
}

/* The names of images and kernels, and the partition value. */
static void
test_bad_names(void)
{
	static const char *const bad[] = { "", "a/b", "a:b", "a\\b", "a b", "a#b", "a\n" };
	char name[80];
	struct zbl_config config;
	struct zbl_config before;
	struct zbl_config scratch;
	enum zbl_config_result result;
	unsigned index;

	load(&config, IMAGE_CFG);
	before = config;
	for (index = 0U; index < sizeof(bad) / sizeof(bad[0]); index++) {
		result = zbl_config_choose_image(&config, &scratch, bad[index], "d.img", "vmunix");
		expect(result == ZBL_CONFIG_BAD_VALUE, "bad system name");
		result = zbl_config_choose_image(&config, &scratch, "r.img", bad[index], "vmunix");
		expect(result == ZBL_CONFIG_BAD_VALUE, "bad data name");
		result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", bad[index]);
		expect(result == ZBL_CONFIG_BAD_VALUE, "bad kernel name");
		expect_unchanged("a bad name changes nothing", &config, &before);
	}
	memset(name, 'n', sizeof(name));
	name[64] = '\0';
	result = zbl_config_choose_image(&config, &scratch, name, "d.img", "vmunix");
	expect(result == ZBL_CONFIG_BAD_VALUE, "name of 64");
	expect_unchanged("name of 64: unchanged", &config, &before);
	name[63] = '\0';
	result = zbl_config_choose_image(&config, &scratch, name, name, name);
	expect(result == ZBL_CONFIG_OK, "name of 63");
	load(&config, IMAGE_CFG);
	before = config;
	result = zbl_config_choose_partition(&config, &scratch, "PART UUID");
	expect(result == ZBL_CONFIG_BAD_VALUE, "bad partition value");
	expect_unchanged("bad partition value: unchanged", &config, &before);
	result = zbl_config_choose_partition(&config, &scratch, "");
	expect(result == ZBL_CONFIG_BAD_VALUE, "empty partition value");
}

/* Compares the check of a text without menu. lines with the loader's two steps. */
static void
check_against_parsers(const char *what, const char *text, const char *reason, unsigned line)
{
	static char split[ZBL_KERN_CONFIG_FILE_MAX + 16];
	struct zbl_uefi_root_config root;
	struct zbl_uefi_kern_config configuration;
	struct zbl_config_report report;
	enum zbl_uefi_root_config_result split_result;
	enum zbl_uefi_kern_config_result parse_result;
	const char *direct_reason;
	unsigned direct_line;
	size_t split_size;
	int usable;
	int use;

	split_size = 0U;
	direct_line = 0U;
	split_result = zbl_uefi_root_config_split(text, strlen(text), split, sizeof(split), &split_size, &root);
	if (split_result != ZBL_UEFI_ROOT_CONFIG_OK) {
		direct_reason = zbl_uefi_root_config_result_name(split_result);
	} else {
		parse_result = zbl_uefi_kern_config_parse(&configuration, split, split_size, VOLUME_UUID, sizeof(VOLUME_UUID), &direct_line);
		direct_reason = zbl_uefi_kern_config_result_name(parse_result);
	}
	expect(strcmp(direct_reason, reason) == 0, what);
	expect(direct_line == line, what);
	for (use = ZBL_CONFIG_FOR_BOOT; use <= ZBL_CONFIG_FOR_SAVE; use++) {
		usable = zbl_config_check(text, strlen(text), (enum zbl_config_use)use, VOLUME_UUID, &workspace, &report);
		if (strcmp(report.reason, reason) != 0 || report.line != line)
			printf("  %s: got %s line %u wanted %s line %u\n", what, report.reason, report.line, reason, line);
		expect(strcmp(report.reason, reason) == 0, what);
		expect(report.line == line, what);
		expect(usable == report.usable, what);
		expect(usable == (strcmp(reason, "ok") == 0), what);
	}
}

/* Group e: the loader's table of accepted and refused files. */
static void
test_check_table(void)
{
	static char text[ZBL_KERN_CONFIG_FILE_MAX + 2];
	struct zbl_config_report report;
	int index;
	int usable;

	check_against_parsers("one per line", "kernel=boot/vmunix-pnc\npanic.test=90\npanic.wait=0\n", "ok", 0U);
	check_against_parsers("rootpart form",
	    "rootpart=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix-pnc\npanic.test=90\npanic.wait=0\n", "ok", 0U);
	check_against_parsers("two on a line",
	    "rootpart=" ROOT_GUID "\nkernel=rootpart:/boot/vmunix-pnc\npanic.test=90 panic.wait=0\n", "invalid-character", 3U);
	check_against_parsers("two on the first line", "panic.wait=3 panic.test=20\nkernel=boot/vmunix\n", "invalid-character", 1U);
	check_against_parsers("two on the last line", "kernel=boot/vmunix\npanic.action=halt panic.test=20,fault\n", "invalid-character", 2U);
	check_against_parsers("a TAB", "kernel=boot/vmunix\npanic.wait=0\tpanic.test=1\n", "invalid-character", 2U);
	check_against_parsers("trailing blank", "kernel=boot/vmunix\npanic.wait=0 \n", "invalid-character", 2U);
	check_against_parsers("leading blank", "kernel=boot/vmunix\n panic.wait=0\n", "invalid-character", 2U);
	check_against_parsers("comment after", "kernel=boot/vmunix\npanic.test=60            # fatal after 60 s\n", "invalid-character", 2U);
	check_against_parsers("comment line", "kernel=boot/vmunix\n#panic.wait=0\n", "unsupported-syntax", 2U);
	check_against_parsers("semicolon", "kernel=boot/vmunix\npanic.wait=0;\n", "unsupported-syntax", 2U);
	check_against_parsers("double quote", "kernel=boot/vmunix\ninit=\"/sbin/init\"\n", "unsupported-syntax", 2U);
	check_against_parsers("single quote", "kernel=boot/vmunix\ninit='x'\n", "unsupported-syntax", 2U);
	check_against_parsers("backslash", "kernel=boot/vmunix\ninit=\\x\n", "unsupported-syntax", 2U);
	check_against_parsers("beyond ASCII", "kernel=boot/vmunix\ninit=\xc3\xa9\n", "invalid-character", 2U);
	check_against_parsers("CRLF", "kernel=boot/vmunix-pnc\r\npanic.test=90\r\npanic.wait=0\r\n", "ok", 0U);
	check_against_parsers("no final LF", "kernel=boot/vmunix-pnc\npanic.wait=0", "ok", 0U);
	check_against_parsers("CR inside", "kernel=boot/vmunix\npanic.wait=0\rpanic.test=1\n", "invalid-line-ending", 2U);
	check_against_parsers("missing kernel", "panic.wait=0\n", "missing-kernel", 0U);
	check_against_parsers("empty file", "", "missing-kernel", 0U);
	check_against_parsers("second kernel", "kernel=boot/vmunix\npanic.wait=0\nkernel=boot/other\n", "duplicate-kernel", 3U);
	check_against_parsers("kernel with ..", "panic.wait=0\nkernel=boot/../vmunix\n", "invalid-kernel-path", 2U);
	check_against_parsers("no value", "kernel=boot/vmunix\n\n\npanic.wait=\n", "malformed-line", 4U);
	check_against_parsers("two parameters on one line", "kernel=boot/vmunix\npanic.wait=0 x\n", "invalid-character", 2U);
	check_against_parsers("no rootpart", "kernel=rootpart:/boot/vmunix\n", "rootpart: without rootpart=", 0U);
	check_against_parsers("two rootpart",
	    "rootpart=" ROOT_GUID "\nrootpart=" SWAP_GUID "\nkernel=rootpart:/boot/vmunix\n", "more than one rootpart=", 0U);
	check_against_parsers("device rootpart", "rootpart=/dev/sda1\nkernel=rootpart:/boot/vmunix\n", "rootpart= is not PARTUUID=", 0U);
	check_against_parsers("bad partuuid", "rootpart=PARTUUID=123\nkernel=rootpart:/boot/vmunix\n", "bad rootpart PARTUUID", 0U);
	strcpy(text, "kernel=boot/vmunix\n");
	for (index = 2; index <= 65; index++)
		strcat(text, "a=b\n");
	check_against_parsers("65 lines", text, "too-many-lines", 65U);

	/* A file beyond 4,096 bytes is refused without being copied. */
	strcpy(text, "kernel=boot/vmunix\n");
	fill(text, 4097U - strlen(text));
	memset(&workspace, 0, sizeof(workspace));
	usable = zbl_config_check(text, strlen(text), ZBL_CONFIG_FOR_BOOT, VOLUME_UUID, &workspace, &report);
	expect(!usable && !report.usable, "4097 bytes");
	expect(strcmp(report.reason, "file-too-long") == 0 && report.line == 0U, "4097 bytes: reason");
	expect(workspace.stripped[0] == 0U && workspace.split[0] == 0U, "4097 bytes: nothing copied");
}

/* One check of a text with menu. lines. */
static void
menu_case(const char *what, const char *text, enum zbl_config_use use, const char *reason, unsigned line)
{
	struct zbl_config_report report;
	int usable;

	usable = zbl_config_check(text, strlen(text), use, VOLUME_UUID, &workspace, &report);
	if (strcmp(report.reason, reason) != 0 || report.line != line)
		printf("  %s: got %s line %u wanted %s line %u\n", what, report.reason, report.line, reason, line);
	expect(strcmp(report.reason, reason) == 0, what);
	expect(report.line == line, what);
	expect(usable == (strcmp(reason, "ok") == 0), what);
}

/* Group e: menu. lines and the line numbers around them. */
static void
test_check_menu_lines(void)
{
	static char text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	const char *bad;
	int index;
	size_t at;

	bad = "menu.wait=3\nkernel=boot/vmunix\nmenu.kernel=x\nbad line\n";
	menu_case("line after menu lines, boot", bad, ZBL_CONFIG_FOR_BOOT, "invalid-character", 4U);
	menu_case("line after menu lines, save", bad, ZBL_CONFIG_FOR_SAVE, "invalid-character", 4U);

	bad = "kernel=boot/vmunix\nmenu.option=a=b c\npanic.wait=0\n";
	menu_case("blank in menu.option, boot", bad, ZBL_CONFIG_FOR_BOOT, "ok", 0U);
	menu_case("blank in menu.option, save", bad, ZBL_CONFIG_FOR_SAVE, "invalid-character", 2U);

	bad = "menu.wait=1\nmenu.option=a b\nkernel=boot/vmunix\nkernel=boot/other\n";
	menu_case("duplicate after menu lines, boot", bad, ZBL_CONFIG_FOR_BOOT, "duplicate-kernel", 4U);
	menu_case("duplicate after menu lines, save", bad, ZBL_CONFIG_FOR_SAVE, "invalid-character", 2U);

	bad = "menu.a=1\r\nmenu.b=2\r\nkernel=boot/vmunix\r\nmenu.c=3\r\npanic.wait=\r\n";
	menu_case("CRLF line numbers", bad, ZBL_CONFIG_FOR_BOOT, "malformed-line", 5U);

	bad = "menu.x=1\npanic.wait=0\n";
	menu_case("only menu and no kernel", bad, ZBL_CONFIG_FOR_BOOT, "missing-kernel", 0U);

	/* menu. lines alone can take the parameters past what the kernel reads. */
	at = (size_t)sprintf(text, "kernel=boot/vmunix\n");
	for (index = 0; index < 7; index++) {
		at += (size_t)sprintf(text + at, "menu.option=");
		memset(text + at, 'v', 480);
		at += 480U;
		text[at++] = '\n';
	}
	text[at] = '\0';
	menu_case("long menu lines, boot", text, ZBL_CONFIG_FOR_BOOT, "ok", 0U);
	menu_case("long menu lines, save", text, ZBL_CONFIG_FOR_SAVE, "parameters-too-long", 8U);
}

/* Group e: what a successful check leaves in the workspace. */
static void
test_check_results(void)
{
	static const uint8_t guid[16] = {
		0x6a, 0x2b, 0x3c, 0x0f, 0x51, 0x7d, 0x0b, 0x4e, 0x9a, 0x47, 0x2c, 0x1d, 0x5e, 0x8f, 0x6a, 0x90,
	};
	struct zbl_config_report report;
	const char *wanted;
	int use;
	int usable;

	for (use = ZBL_CONFIG_FOR_BOOT; use <= ZBL_CONFIG_FOR_SAVE; use++) {
		usable = zbl_config_check(IMAGE_CFG, strlen(IMAGE_CFG), (enum zbl_config_use)use, VOLUME_UUID, &workspace, &report);
		expect(usable && strcmp(report.reason, "ok") == 0 && report.line == 0U, "image passes");
		expect(strcmp(workspace.configuration.kernel_path, "vmunix-35") == 0, "image kernel path");
		wanted = "boot0=UUID=1234-ABCD login=graphical overlay-root=boot0:rootfs-35.img overlay-data=boot0:data.img";
		expect(strcmp(workspace.configuration.parameter_record.text, wanted) == 0, "image parameters without menu lines");
		expect(workspace.root.kernel_on_root == 0, "image: kernel on the FAT volume");

		usable = zbl_config_check(PARTITION_CFG, strlen(PARTITION_CFG), (enum zbl_config_use)use, VOLUME_UUID, &workspace, &report);
		expect(usable, "partition passes");
		expect(strcmp(workspace.configuration.kernel_path, "boot/vmunix") == 0, "partition kernel path");
		wanted = "boot0=UUID=1234-ABCD rootpart=" ROOT_GUID " swap0=" SWAP_GUID " login=graphical";
		expect(strcmp(workspace.configuration.parameter_record.text, wanted) == 0, "partition parameters");
		expect(workspace.root.kernel_on_root == 1, "partition: kernel on the root");
		expect(memcmp(workspace.root.partuuid, guid, sizeof(guid)) == 0, "partition: PARTUUID");
	}
}

/* One boot0= question. */
static void
boot0_case(const char *text, const char *partuuid, int wanted)
{
	struct zbl_config config;

	load(&config, text);
	expect(zbl_config_boot0_is(&config, VOLUME_UUID, partuuid) == wanted, text);
}

/* Whether boot0= names the selected volume. */
static void
test_boot0(void)
{
	const char *guid = "0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90";

	boot0_case("kernel=a\n", guid, 1);
	boot0_case("kernel=a\n", NULL, 1);
	boot0_case("boot0=UUID=1234-abcd\n", NULL, 1);
	boot0_case("boot0=UUID=1234-ABCD\r\n", NULL, 1);
	boot0_case("boot0=UUID=1234-ABCE\n", guid, 0);
	boot0_case("boot0=UUID=1234-ABCDE\n", guid, 0);
	boot0_case("boot0=UUID=1234-ABC\n", guid, 0);
	boot0_case("boot0=PARTUUID=0f3c2b6a-7d51-4e0b-9a47-2c1d5e8f6a90\n", guid, 1);
	boot0_case("boot0=PARTUUID=0f3c2b6a-7d51-4e0b-9a47-2c1d5e8f6a90\n", NULL, 0);
	boot0_case("boot0=PARTUUID=1F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90\n", guid, 0);
	boot0_case("boot0=LABEL=x\n", guid, 0);
	boot0_case("boot0=/dev/sda1\n", guid, 0);
	boot0_case("boot0=UUID=1234-ABCD\nboot0=UUID=1234-ABCD\n", guid, 0);
}

/* menu.wait=, the image question, strip and the names of results. */
static void
test_small_readers(void)
{
	static const struct {
		const char *text;
		unsigned wait;
	} waits[] = {
		{ "a=1\n", 1500U }, { "menu.wait=0\n", 0U }, { "menu.wait=30\n", 30000U },
		{ "menu.wait=31\n", 1500U }, { "menu.wait=1\n", 1000U }, { "menu.wait=05\n", 5000U },
		{ "menu.wait=5\n", 5000U }, { "menu.wait=100\n", 1500U }, { "menu.wait=x\n", 1500U },
		{ "menu.wait=1x\n", 1500U }, { "menu.wait=1.5\n", 1500U }, { "menu.wait=2.5\n", 1500U },
		{ "menu.wait=\n", 1500U }, { "menu.wait=-1\n", 1500U }, { "menu.wait=7\r\n", 7000U },
		{ "menu.wait=3\nmenu.wait=9\n", 3000U }, { "menu.wait=99\n", 1500U }, { "xmenu.wait=9\n", 1500U },
	};
	struct zbl_config config;
	const char *source;
	const char *wanted;
	char output[256];
	size_t size;
	unsigned index;
	unsigned other;
	int distinct;

	for (index = 0U; index < sizeof(waits) / sizeof(waits[0]); index++) {
		load(&config, waits[index].text);
		expect(zbl_config_wait(&config) == waits[index].wait, waits[index].text);
	}

	load(&config, "a=1\noverlay-root=boot0:x\n");
	expect(zbl_config_uses_image(&config), "an overlay-root= line is an image");
	load(&config, "overlay-data=boot0:x\nmenu.overlay-root=y\n");
	expect(!zbl_config_uses_image(&config), "no overlay-root= line is no image");

	source = "menu.a=1\nkernel=b\r\nmenu.b=2\r\nmenux=1\r\nxmenu.a=1\n\nmenu=1\nmenu.\nlast=v\nmenu.tail=1";
	wanted = "kernel=b\r\nmenux=1\r\nxmenu.a=1\n\nmenu=1\nlast=v\n";
	size = zbl_config_strip_menu(source, strlen(source), output);
	expect(size == strlen(wanted) && memcmp(output, wanted, size) == 0, "strip");
	size = zbl_config_strip_menu(source, 0U, output);
	expect(size == 0U, "strip nothing");

	for (index = 0U; index <= (unsigned)ZBL_CONFIG_NO_PARTITION; index++) {
		distinct = 1;
		for (other = 0U; other < index; other++) {
			if (strcmp(zbl_config_result_name((enum zbl_config_result)index),
			    zbl_config_result_name((enum zbl_config_result)other)) == 0)
				distinct = 0;
		}
		expect(distinct && zbl_config_result_name((enum zbl_config_result)index)[0] != '\0', "result names");
	}
}

/* The random group's next number below a bound. */
static uint32_t
random_number(uint32_t bound)
{
	random_state = random_state * 1103515245U + 12345U;
	return (random_state >> 16) % bound;
}

/* A value for a random set: mostly short, now and then near the line bound. */
static void
random_value(char *value, size_t capacity)
{
	static const char *const pool[] = {
		"1", "x=y", "boot0:swapfile", ROOT_GUID, SWAP_GUID, "rootpart:/boot/vmunix",
		"rootpart:/boot/logo.png", "vmunix", "UUID=12", "/dev/sda2", "kmsg=console",
	};
	size_t length;
	size_t index;

	if (random_number(8U) == 0U) {
		length = 100U + random_number(430U);
		if (length >= capacity)
			length = capacity - 1U;
		for (index = 0U; index < length; index++)
			value[index] = 'v';
		value[length] = '\0';
		return;
	}
	strcpy(value, pool[random_number((uint32_t)(sizeof(pool) / sizeof(pool[0])))]);
}

/* A text of valid lines, within the bounds. */
static void
random_file(struct zbl_config *config)
{
	static const char *const lines[] = {
		"kernel=rootpart:/boot/vmunix", "rootpart=" ROOT_GUID, "swap0=" SWAP_GUID, "swap1=boot0:swapfile",
		"login=graphical", "kmsg=console", "kmsg.debug=gpu", "", "menu.wait=2", "menu.option=a=b",
		"logo=rootpart:/boot/logo.png", "unknown.name=1", "swap01=UUID=1", "panic.wait=0",
	};
	char text[ZBL_KERN_CONFIG_FILE_MAX + 1];
	const char *ending;
	size_t at;
	uint32_t count;
	uint32_t index;

	ending = random_number(4U) == 0U ? "\r\n" : "\n";
	count = random_number(14U);
	at = 0U;
	text[0] = '\0';
	for (index = 0U; index < count; index++) {
		at += (size_t)sprintf(text + at, "%s%s",
		    lines[random_number((uint32_t)(sizeof(lines) / sizeof(lines[0])))],
		    index + 1U == count && random_number(3U) == 0U ? "" : ending);
	}
	load(config, text);
}

/* Group f: many edits in a row keep the bounds and the lines they do not name. */
static void
test_random(void)
{
	static const char *const names[] = {
		"kernel", "rootpart", "swap0", "swap1", "swap01", "logo", "login", "kmsg", "kmsg.debug",
		"overlay-root", "overlay-data", "menu.wait", "menu.option", "a", "b", "c", "d", "e",
	};
	static const char *const converted[] = {
		"kernel", "rootpart", "swap0", "swap1", "swap2", "swap3", "logo", "overlay-root", "overlay-data",
		"menu.kernel", "menu.rootpart", "menu.swap0", "menu.swap1", "menu.swap2", "menu.swap3", "menu.logo", NULL,
	};
	struct zbl_config config;
	struct zbl_config before;
	struct zbl_config scratch;
	const char *touched[2];
	const char *const *list;
	const char *name;
	const char *kernel;
	char value[600];
	enum zbl_config_result result;
	uint32_t action;
	int round;
	int refused;
	int converted_count;
	int bounded;
	int same;

	random_state = RANDOM_SEED;
	refused = 0;
	converted_count = 0;
	bounded = 1;
	same = 1;
	random_file(&config);
	for (round = 0; round < RANDOM_ROUNDS; round++) {
		if (random_number(60U) == 0U)
			random_file(&config);
		before = config;
		action = random_number(10U);
		touched[0] = NULL;
		touched[1] = NULL;
		list = touched;
		result = ZBL_CONFIG_OK;
		if (action < 5U) {
			name = names[random_number((uint32_t)(sizeof(names) / sizeof(names[0])))];
			random_value(value, sizeof(value));
			touched[0] = name;
			result = zbl_config_set(&config, name, value);
			if (result == ZBL_CONFIG_OK) {
				expect_get("random set reads back", &config, name, 0U, value);
				expect_get("random set leaves one", &config, name, 1U, NULL);
			}
		} else if (action < 7U) {
			name = names[random_number((uint32_t)(sizeof(names) / sizeof(names[0])))];
			touched[0] = name;
			zbl_config_unset(&config, name);
			expect_get("random unset", &config, name, 0U, NULL);
		} else if (action < 9U) {
			list = converted;
			kernel = "vmunix";
			if (random_number(3U) == 0U)
				kernel = NULL;
			result = zbl_config_choose_image(&config, &scratch, "r.img", "d.img", kernel);
			if (result == ZBL_CONFIG_OK) {
				converted_count++;
				expect(zbl_config_uses_image(&config), "random image");
			}
		} else {
			list = converted;
			if (random_number(2U) == 0U)
				result = zbl_config_choose_partition(&config, &scratch, ROOT_GUID);
			else
				result = zbl_config_choose_partition(&config, &scratch, NULL);
			if (result == ZBL_CONFIG_OK)
				expect(!zbl_config_uses_image(&config), "random partition");
		}
		if (result != ZBL_CONFIG_OK) {
			refused++;
			expect_unchanged("random refusal changes nothing", &config, &before);
		}
		if (!within_bounds(&config))
			bounded = 0;
		if (!other_lines_same(&before, &config, list))
			same = 0;
	}
	expect(bounded, "random: within the bounds");
	expect(same, "random: the other lines stay");
	expect(refused > 20, "random: refusals happen");
	expect(converted_count > 20, "random: conversions happen");
}
