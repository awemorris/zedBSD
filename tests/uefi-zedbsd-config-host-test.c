/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the UEFI loader's reading of zedbsd.cfg and zedonce.cfg
 * (bootloader/uefi/zedbsd-config.c and root-config.c, linked as they are
 * built).  The loader's order is followed: the rootpart: split first, then
 * the shared parser.
 *
 * It fixes what a one-time file shows when it is written in the
 * command-line form (two parameters on one line): the whole file is
 * rejected, nothing of it is kept, the failing line is reported, the report
 * names zedonce.cfg, and the screen is held for the reader.  The examples of
 * section 13.4 of docs/specs/kernel-boot-parameters.md are the input of the
 * last group, so the document cannot drift from the parser.
 *
 * Expected values are written out by hand from the grammar of section 9
 * (one parameter on each line, no blank, TAB, #, ;, quote or backslash),
 * not taken from what the code answers.
 *
 * tests/uefi-zedbsd-config-host-test.sh builds and runs it with the path of
 * the document.  The last line is "PASS" or "FAIL".
 */

#include "../bootloader/uefi/zedbsd-config.h"
#include "../bootloader/uefi/root-config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The serial of the volume the parser is given. */
#define VOLUME_UUID "1234-ABCD"

/* The largest example the document group reads from a fence. */
#define FENCE_MAX 2048

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/* What the loader's two steps gave for one file. */
struct loaded {
	enum zbl_uefi_root_config_result split;
	enum zbl_uefi_kern_config_result parse;
	unsigned error_line;
	struct zbl_uefi_root_config root;
	struct zbl_uefi_kern_config configuration;
};

static void expect(int condition, const char *what);
static void expect_text(const char *what, const char *got, const char *wanted);
static void load(struct loaded *loaded, const char *text);
static int configuration_is_zero(const struct zbl_uefi_kern_config *configuration);
static void expect_rejected(const char *what, const char *text, enum zbl_uefi_kern_config_result result, unsigned line);
static const char *record_text(const struct loaded *loaded);
static void test_one_per_line(void);
static void test_two_on_a_line(void);
static void test_other_blanks_and_syntax(void);
static void test_line_endings(void);
static void test_error_line(void);
static void test_rejection_text(void);
static int fence_read(const char *document, const char *heading, int which, char *buffer, size_t capacity);
static void test_document(const char *path);

int
main(int argc, char **argv)
{
	test_one_per_line();
	test_two_on_a_line();
	test_other_blanks_and_syntax();
	test_line_endings();
	test_error_line();
	test_rejection_text();
	if (argc > 1)
		test_document(argv[1]);
	else
		expect(0, "the document's path is given");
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

/* Compares two texts and shows both on a difference. */
static void
expect_text(const char *what, const char *got, const char *wanted)
{
	int same;

	same = (strcmp(got, wanted) == 0);
	if (!same)
		printf("  %s: got \"%s\" wanted \"%s\"\n", what, got, wanted);
	expect(same, what);
}

/* Runs the loader's two steps on a file's text. */
static void
load(struct loaded *loaded, const char *text)
{
	static char split[ZBL_KERN_CONFIG_FILE_MAX + 16];
	size_t split_size;

	memset(loaded, 0xa5, sizeof(*loaded));
	loaded->error_line = 0xfffffffeU;
	split_size = 0U;
	loaded->split = zbl_uefi_root_config_split(text, strlen(text), split, sizeof(split),
	    &split_size, &loaded->root);
	loaded->parse = zbl_uefi_kern_config_parse(&loaded->configuration, split, split_size,
	    VOLUME_UUID, sizeof(VOLUME_UUID), &loaded->error_line);
}

/* Reports whether the whole result object is zero. */
static int
configuration_is_zero(const struct zbl_uefi_kern_config *configuration)
{
	const unsigned char *bytes;
	size_t index;

	bytes = (const unsigned char *)configuration;
	for (index = 0U; index < sizeof(*configuration); index++) {
		if (bytes[index] != 0U)
			return 0;
	}
	return 1;
}

/* Checks that a file is refused with a result at a line and leaves nothing behind. */
static void
expect_rejected(const char *what, const char *text, enum zbl_uefi_kern_config_result result, unsigned line)
{
	struct loaded loaded;

	load(&loaded, text);
	if (loaded.parse != result) {
		printf("  %s: got %s wanted %s\n", what,
		    zbl_uefi_kern_config_result_name(loaded.parse),
		    zbl_uefi_kern_config_result_name(result));
	}
	expect(loaded.split == ZBL_UEFI_ROOT_CONFIG_OK, what);
	expect(loaded.parse == result, what);
	if (loaded.error_line != line)
		printf("  %s: line %u wanted %u\n", what, loaded.error_line, line);
	expect(loaded.error_line == line, what);
	expect(configuration_is_zero(&loaded.configuration), what);
}

/* The parameter text the parser built, as a C string. */
static const char *
record_text(const struct loaded *loaded)
{
	return loaded->configuration.parameter_record.text;
}

/* Group 1: a file with one parameter on each line is accepted. */
static void
test_one_per_line(void)
{
	struct loaded loaded;

	load(&loaded, "kernel=boot/vmunix-pnc\npanic.test=90\npanic.wait=0\n");
	expect(loaded.split == ZBL_UEFI_ROOT_CONFIG_OK, "one per line: split");
	expect(loaded.parse == ZBL_UEFI_KERN_CONFIG_OK, "one per line: parse");
	expect(loaded.error_line == 0U, "one per line: no failing line");
	expect_text("one per line: kernel path", loaded.configuration.kernel_path, "boot/vmunix-pnc");
	expect_text("one per line: parameters", record_text(&loaded),
	    "boot0=UUID=1234-ABCD panic.test=90 panic.wait=0");
	expect(loaded.configuration.parameter_record.length == strlen("boot0=UUID=1234-ABCD panic.test=90 panic.wait=0"),
	    "one per line: parameter length");

	/* The form of the one-time file that tests a kernel on the root partition. */
	load(&loaded, "rootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90\n"
	    "kernel=rootpart:/boot/vmunix-pnc\npanic.test=90\npanic.wait=0\n");
	expect(loaded.split == ZBL_UEFI_ROOT_CONFIG_OK, "rootpart form: split");
	expect(loaded.parse == ZBL_UEFI_KERN_CONFIG_OK, "rootpart form: parse");
	expect(loaded.root.kernel_on_root == 1, "rootpart form: kernel is on the root");
	expect_text("rootpart form: kernel path", loaded.configuration.kernel_path, "boot/vmunix-pnc");
	expect_text("rootpart form: parameters", record_text(&loaded),
	    "boot0=UUID=1234-ABCD rootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90 panic.test=90 panic.wait=0");
}

/* Group 2: two parameters on one line reject the whole file, kernel= included. */
static void
test_two_on_a_line(void)
{
	/* The shape the desktop test used: rootpart, kernel, then two parameters on line 3. */
	expect_rejected("two on a line",
	    "rootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90\n"
	    "kernel=rootpart:/boot/vmunix-pnc\n"
	    "panic.test=90 panic.wait=0\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 3U);

	/* Without a rootpart, on the first line and on a later one. */
	expect_rejected("two on the first line", "panic.wait=3 panic.test=20\nkernel=boot/vmunix\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 1U);
	expect_rejected("two on the last line", "kernel=boot/vmunix\npanic.action=halt panic.test=20,fault\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 2U);
}

/* Group 3: a TAB, a trailing blank, a comment and the other refused syntax. */
static void
test_other_blanks_and_syntax(void)
{
	expect_rejected("a TAB between two parameters", "kernel=boot/vmunix\npanic.wait=0\tpanic.test=1\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 2U);
	expect_rejected("a blank at the end of a line", "kernel=boot/vmunix\npanic.wait=0 \n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 2U);
	expect_rejected("a blank at the start of a line", "kernel=boot/vmunix\n panic.wait=0\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 2U);
	expect_rejected("a comment after a parameter", "kernel=boot/vmunix\npanic.test=60            # fatal after 60 s\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 2U);
	expect_rejected("a comment line", "kernel=boot/vmunix\n#panic.wait=0\n",
	    ZBL_UEFI_KERN_CONFIG_UNSUPPORTED_SYNTAX, 2U);
	expect_rejected("a semicolon", "kernel=boot/vmunix\npanic.wait=0;\n",
	    ZBL_UEFI_KERN_CONFIG_UNSUPPORTED_SYNTAX, 2U);
	expect_rejected("a double quote", "kernel=boot/vmunix\ninit=\"/sbin/init\"\n",
	    ZBL_UEFI_KERN_CONFIG_UNSUPPORTED_SYNTAX, 2U);
	expect_rejected("a single quote", "kernel=boot/vmunix\ninit='x'\n",
	    ZBL_UEFI_KERN_CONFIG_UNSUPPORTED_SYNTAX, 2U);
	expect_rejected("a backslash", "kernel=boot/vmunix\ninit=\\x\n",
	    ZBL_UEFI_KERN_CONFIG_UNSUPPORTED_SYNTAX, 2U);
	expect_rejected("a byte beyond ASCII", "kernel=boot/vmunix\ninit=\xc3\xa9\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, 2U);
}

/* Group 4: CRLF files are accepted as before; a stray CR is not. */
static void
test_line_endings(void)
{
	struct loaded lf;
	struct loaded crlf;

	load(&lf, "kernel=boot/vmunix-pnc\npanic.test=90\npanic.wait=0\n");
	load(&crlf, "kernel=boot/vmunix-pnc\r\npanic.test=90\r\npanic.wait=0\r\n");
	expect(crlf.parse == ZBL_UEFI_KERN_CONFIG_OK, "CRLF: parse");
	expect_text("CRLF: kernel path", crlf.configuration.kernel_path, lf.configuration.kernel_path);
	expect_text("CRLF: parameters", record_text(&crlf), "boot0=UUID=1234-ABCD panic.test=90 panic.wait=0");
	expect(crlf.configuration.parameter_record.length == lf.configuration.parameter_record.length,
	    "CRLF: parameter length");

	/* No final line feed is accepted too. */
	load(&lf, "kernel=boot/vmunix-pnc\npanic.wait=0");
	expect(lf.parse == ZBL_UEFI_KERN_CONFIG_OK, "no final line feed: parse");

	expect_rejected("a CR in the middle of a line", "kernel=boot/vmunix\npanic.wait=0\rpanic.test=1\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_LINE_ENDING, 2U);
}

/* Group 5: which line is reported for each kind of failure. */
static void
test_error_line(void)
{
	struct loaded loaded;
	enum zbl_uefi_kern_config_result result;
	const char *without_line;
	char text[ZBL_KERN_CONFIG_FILE_MAX];
	int index;

	/* A missing kernel= belongs to no line. */
	load(&loaded, "panic.wait=0\n");
	expect(loaded.parse == ZBL_UEFI_KERN_CONFIG_MISSING_KERNEL, "missing kernel: result");
	expect(loaded.error_line == 0U, "missing kernel: no line");
	expect(configuration_is_zero(&loaded.configuration), "missing kernel: nothing kept");

	/* A second kernel= is reported at its own line. */
	expect_rejected("a second kernel=", "kernel=boot/vmunix\npanic.wait=0\nkernel=boot/other\n",
	    ZBL_UEFI_KERN_CONFIG_DUPLICATE_KERNEL, 3U);

	/* A bad kernel path is reported at its line. */
	expect_rejected("a kernel path with ..", "panic.wait=0\nkernel=boot/../vmunix\n",
	    ZBL_UEFI_KERN_CONFIG_INVALID_KERNEL_PATH, 2U);

	/* A line without a value is reported at its line, blank lines counted. */
	expect_rejected("a line without a value", "kernel=boot/vmunix\n\n\npanic.wait=\n",
	    ZBL_UEFI_KERN_CONFIG_MALFORMED_LINE, 4U);

	/* The 65th line is the first one over the bound. */
	text[0] = '\0';
	strcat(text, "kernel=boot/vmunix\n");
	for (index = 2; index <= 65; index++)
		strcat(text, "a=b\n");
	expect_rejected("a file of 65 lines", text, ZBL_UEFI_KERN_CONFIG_TOO_MANY_LINES, 65U);

	/* A caller that does not want the line gives NULL and is not hurt. */
	without_line = "kernel=boot/vmunix\npanic.wait=0 x\n";
	result = zbl_uefi_kern_config_parse(&loaded.configuration, without_line, strlen(without_line),
	    VOLUME_UUID, sizeof(VOLUME_UUID), NULL);
	expect(result == ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, "NULL error_line: result");
}

/* Group 6: the report of a rejection and the wait that follows it. */
static void
test_rejection_text(void)
{
	struct zbl_uefi_config_rejection rejection;
	char long_reason[400];

	/* A rejected zedonce.cfg names zedonce.cfg, the reason and the line, and is held. */
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDONCE, "invalid-character", 3U);
	expect(strncmp(rejection.text, "zedonce.cfg rejected: invalid-character (line 3)\n", 49U) == 0,
	    "zedonce rejection: first line");
	expect(strstr(rejection.text, "zedbsd.cfg") == NULL, "zedonce rejection: does not name zedbsd.cfg");
	expect(strstr(rejection.text, "one parameter per line") != NULL, "zedonce rejection: says the rule");
	expect(rejection.hold_seconds == 10U, "zedonce rejection: held for 10 s");
	expect(rejection.text[strlen(rejection.text) - 1U] == '\n', "zedonce rejection: ends the line");

	/* A rejected zedbsd.cfg names zedbsd.cfg and is not held. */
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDBSD, "invalid-character", 3U);
	expect_text("zedbsd rejection: text", rejection.text, "zedbsd.cfg rejected: invalid-character (line 3)\n");
	expect(rejection.hold_seconds == 0U, "zedbsd rejection: not held");

	/* A failure that belongs to no line has no line in the text. */
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDBSD, "missing-kernel", 0U);
	expect_text("no line: text", rejection.text, "zedbsd.cfg rejected: missing-kernel\n");
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDONCE, "missing-kernel", 0U);
	expect(strncmp(rejection.text, "zedonce.cfg rejected: missing-kernel\n", 37U) == 0, "no line: once text");
	expect(rejection.hold_seconds == 10U, "no line: once held");

	/* The largest line number is written whole. */
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDBSD, "x", 4294967295U);
	expect_text("largest line: text", rejection.text, "zedbsd.cfg rejected: x (line 4294967295)\n");

	/* A missing reason is named unknown. */
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDBSD, NULL, 1U);
	expect_text("no reason: text", rejection.text, "zedbsd.cfg rejected: unknown (line 1)\n");

	/* A reason longer than the room is cut and the text stays terminated inside the buffer. */
	memset(long_reason, 'r', sizeof(long_reason) - 1U);
	long_reason[sizeof(long_reason) - 1U] = '\0';
	memset(&rejection, 0xa5, sizeof(rejection));
	zbl_uefi_config_rejection_describe(&rejection, ZBL_UEFI_CONFIG_FILE_ZEDONCE, long_reason, 7U);
	expect(memchr(rejection.text, '\0', sizeof(rejection.text)) != NULL, "long reason: terminated");
	expect(strlen(rejection.text) < sizeof(rejection.text), "long reason: inside the buffer");
	expect(rejection.hold_seconds == 10U, "long reason: still held");

	/* A call with no object does nothing. */
	zbl_uefi_config_rejection_describe(NULL, ZBL_UEFI_CONFIG_FILE_ZEDONCE, "x", 1U);
	expect(1, "no object: returns");
}

/*
 * Reads the Nth (0-based) text fence under a heading of the document into
 * buffer.  Returns 1 when found.
 */
static int
fence_read(const char *document, const char *heading, int which, char *buffer, size_t capacity)
{
	const char *at;
	const char *end;
	size_t length;

	at = strstr(document, heading);
	if (at == NULL)
		return 0;
	for (;;) {
		at = strstr(at, "```text\n");
		if (at == NULL)
			return 0;
		at += strlen("```text\n");
		if (which == 0)
			break;
		at = strstr(at, "```");
		if (at == NULL)
			return 0;
		at += 3;
		which--;
	}
	end = strstr(at, "```");
	if (end == NULL)
		return 0;
	length = (size_t)(end - at);
	if (length + 1U > capacity)
		return 0;
	memcpy(buffer, at, length);
	buffer[length] = '\0';
	return 1;
}

/* Group 7: the examples of section 13.4 are what the parser accepts and rejects. */
static void
test_document(const char *path)
{
	static char document[1 << 17];
	char file_form[FENCE_MAX];
	char cmdline_form[FENCE_MAX];
	char candidate[FENCE_MAX + 64];
	struct loaded loaded;
	FILE *stream;
	size_t size;
	char *line;
	char *next;
	int found;
	int blanks;
	int plain;

	stream = fopen(path, "r");
	if (stream == NULL) {
		expect(0, "the document opens");
		return;
	}
	size = fread(document, 1U, sizeof(document) - 1U, stream);
	document[size] = '\0';
	fclose(stream);
	expect(size > 1000U && size < sizeof(document) - 1U, "the document is read whole");

	/* The first fence is the file form and must be a file the loader takes. */
	found = fence_read(document, "### 13.4", 0, file_form, sizeof(file_form));
	expect(found, "13.4: the file-form fence is found");
	if (found) {
		load(&loaded, file_form);
		expect(loaded.split == ZBL_UEFI_ROOT_CONFIG_OK, "13.4 file form: split");
		expect(loaded.parse == ZBL_UEFI_KERN_CONFIG_OK, "13.4 file form: parse");
		expect_text("13.4 file form: kernel path", loaded.configuration.kernel_path, "boot/vmunix");
		expect_text("13.4 file form: parameters", record_text(&loaded),
		    "boot0=UUID=1234-ABCD panic.action=halt panic.test=20,fault");
	}

	/* The second fence is the cmdline form: each line with a blank is refused as a file. */
	found = fence_read(document, "### 13.4", 1, cmdline_form, sizeof(cmdline_form));
	expect(found, "13.4: the cmdline-form fence is found");
	if (!found)
		return;
	blanks = 0;
	plain = 0;
	for (line = cmdline_form; *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next == NULL)
			next = line + strlen(line);
		else
			*next++ = '\0';
		if (line[0] == '\0')
			continue;
		snprintf(candidate, sizeof(candidate), "kernel=boot/vmunix\n%s\n", line);
		load(&loaded, candidate);
		if (strchr(line, ' ') != NULL) {
			blanks++;
			expect(loaded.parse == ZBL_UEFI_KERN_CONFIG_INVALID_CHARACTER, "13.4 cmdline form: a line with a blank is refused as a file");
			expect(loaded.error_line == 2U, "13.4 cmdline form: refused at its line");
		} else {
			plain++;
			expect(loaded.parse == ZBL_UEFI_KERN_CONFIG_OK, "13.4 cmdline form: a line with one parameter is a valid line");
		}
	}
	expect(blanks >= 2, "13.4 cmdline form: it shows lines with two parameters");
	expect(plain >= 1, "13.4 cmdline form: it shows lines with one parameter");

	/* No fence of the section holds a comment, which no file accepts. */
	expect(strstr(file_form, "#") == NULL, "13.4 file form: no comment");
	expect(strstr(cmdline_form, "#") == NULL, "13.4 cmdline form: no comment");
}
