/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what the editing characters of a terminal leave on its screen.
 *
 * A case writes a prompt as a program does, types keys, and compares the last
 * row of a small terminal that is sent the output: its text, the column of its
 * cursor, and the bytes of the line still being edited.
 *
 * The small terminal knows nothing of the kernel's tables.  It gives a
 * character the columns this file lists for it, moves back without wiping for
 * a backspace, and moves to the next multiple of eight for a tab.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/limits.h>
#include <uapi/termios.h>

#include "kern/tty/tty-input.h"
#include "kern/tty/tty-output.h"

#define TTY_INPUT_MAX ((unsigned)MAX_INPUT)
#define kern_memset memset

/* The keys. */
#define ERASE "\x7f"
#define WORD "\x17"
#define KILL "\x15"
#define REPRINT "\x12"

/* Characters of two columns, of none and of one: U+3042, U+1F600, U+3099, U+0301, U+00E9. */
#define HIRAGANA "\xe3\x81\x82"
#define FACE "\xf0\x9f\x98\x80"
#define VOICED "\xe3\x82\x99"
#define ACUTE "\xcc\x81"
#define E_ACUTE "\xc3\xa9"

#define SCREEN_COLUMNS 1200U
#define MODES (ECHO | ECHOE | ECHOK | ECHOCTL | ICANON | IEXTEN | ISIG)

/* The stand-ins for the kernel's terminal. */
struct wait_queue {
	int unused;
};

struct tty {
	struct termios termios;
	uint8_t input[TTY_INPUT_MAX];
	uint8_t input_ends_line[TTY_INPUT_MAX / 8U];
	uint8_t input_ends_file[TTY_INPUT_MAX / 8U];
	unsigned input_head;
	unsigned input_tail;
	unsigned input_used;
	unsigned line_used;
	struct tty_column output_column;
	struct tty_column line_column;
	unsigned line_shown;
	struct wait_queue read_waitq;
};

struct tty_input_result {
	uint8_t echo[256U * 6U + 4U];
	size_t echo_length;
};

static void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

#include EXTRACTED

/* The row the small terminal shows: a character in its first cell, "" in its second. */
static char cells[SCREEN_COLUMNS][16];
static unsigned cursor;
static unsigned rows;
static char pending[5];
static unsigned pending_used;

static struct tty tty;
static unsigned failures;
static unsigned cases;

static unsigned screen_width(const char *character);
static void screen_put(const char *character);
static void screen_byte(uint8_t byte);
static void send(const uint8_t *bytes, size_t length, int echo);
static void type(const char *keys, size_t length);
static void start(unsigned lflag, unsigned oflag, const char *prompt);
static void expect(const char *what, const char *row, unsigned column, unsigned row_number, const char *line);
static void check_case(const char *what, const char *prompt, const char *keys, const char *row, unsigned column, const char *line);
static void test_tab(void);
static void test_characters(void);
static void test_controls(void);
static void test_word_and_kill(void);
static void test_disturbed(void);
static void test_long(void);
static unsigned line_length(void);
static int line_is_utf8(void);
static void press(uint8_t key, struct tty_input_result *result);
static void holds(const char *what, int condition);
static void test_whole_characters(void);
static void test_stray_bytes(void);
static void test_limits(void);

/*
 * Runs every case and reports the outcome.
 */
int
main(
	void)
{
	test_tab();
	test_characters();
	test_controls();
	test_word_and_kill();
	test_disturbed();
	test_long();
	test_whole_characters();
	test_stray_bytes();
	test_limits();

	/* Reports a failure. */
	if (failures != 0U) {
		printf("tty-edit-host-test: FAIL (%u of %u)\n", failures, cases);
		return 1;
	}

	/* Succeeded: every case passed. */
	printf("tty-edit-host-test: ok (%u)\n", cases);
	return 0;
}

/* The columns of a character this file uses. */
static unsigned
screen_width(
	const char *character)
{
	if (strcmp(character, HIRAGANA) == 0 || strcmp(character, FACE) == 0)
		return 2U;
	if (strcmp(character, VOICED) == 0 || strcmp(character, ACUTE) == 0)
		return 0U;

	/* Every other one takes a column, and so does what is no character. */
	return 1U;
}

/* Shows one character at the cursor. */
static void
screen_put(
	const char *character)
{
	unsigned width;

	/* A mark joins the character before it. */
	width = screen_width(character);
	if (width == 0U) {
		if (cursor != 0U) {
			width = cursor - 1U;
			while (width != 0U && cells[width][0] == '\0')
				width--;
			strncat(cells[width], character, sizeof(cells[width]) - strlen(cells[width]) - 1U);
		}

		return;
	}

	/* The rest fills one cell or two. */
	strcpy(cells[cursor], character);
	if (width == 2U)
		cells[cursor + 1U][0] = '\0';
	cursor += width;
}

/* Takes one byte of output. */
static void
screen_byte(
	uint8_t byte)
{
	unsigned index;
	unsigned length;

	/* Gathers a character of more than one byte. */
	if (byte >= 0x80U) {
		if (byte >= 0xc0U)
			pending_used = 0U;
		if (pending_used < 4U)
			pending[pending_used++] = (char)byte;
		pending[pending_used] = '\0';
		length = 2U;
		if ((uint8_t)pending[0] >= 0xe0U)
			length = 3U;
		if ((uint8_t)pending[0] >= 0xf0U)
			length = 4U;
		if (pending_used == length) {
			screen_put(pending);
			pending_used = 0U;
		}

		return;
	}

	/* Moves the cursor, or shows a character. */
	switch (byte) {
	case '\n':
		for (index = 0U; index < SCREEN_COLUMNS; index++)
			strcpy(cells[index], " ");
		rows++;
		break;
	case '\r':
		cursor = 0U;
		break;
	case '\b':
		if (cursor != 0U)
			cursor--;
		break;
	case '\t':
		cursor = (cursor | 7U) + 1U;
		break;
	case '\a':
		break;
	default:
		pending[0] = (char)byte;
		pending[1] = '\0';
		pending_used = 0U;
		screen_put(pending);
		break;
	}
}

/* Sends bytes through the output processing, as an echo or as a program's output. */
static void
send(
	const uint8_t *bytes,
	size_t length,
	int echo)
{
	struct tty_output_step step;
	size_t index;
	unsigned sent;

	for (index = 0U; index < length; index++) {
		tty_output_process(tty.termios.c_oflag, &tty.output_column, bytes[index], &step);
		for (sent = 0U; sent < step.length; sent++)
			screen_byte(step.bytes[sent]);

		/* A program's output moves the line away from where it was echoed. */
		if (!echo)
			tty.line_shown = 0U;
	}
}

/* Types keys, each echoed before the next. */
static void
type(
	const char *keys,
	size_t length)
{
	static struct tty_input_result result;
	size_t index;

	for (index = 0U; index < length; index++) {
		memset(&result, 0, sizeof(result));
		tty_canonical_byte_locked(&tty, (uint8_t)keys[index], 0, &result);
		send(result.echo, result.echo_length, 1);
	}
}

/* Starts a terminal with an empty screen and a prompt on it. */
static void
start(
	unsigned lflag,
	unsigned oflag,
	const char *prompt)
{
	unsigned index;

	memset(&tty, 0, sizeof(tty));
	memset(tty.termios.c_cc, 0xff, sizeof(tty.termios.c_cc));
	tty.termios.c_lflag = lflag;
	tty.termios.c_oflag = oflag;
	tty.termios.c_cc[VERASE] = 0x7f;
	tty.termios.c_cc[VWERASE] = 0x17;
	tty.termios.c_cc[VKILL] = 0x15;
	tty.termios.c_cc[VREPRINT] = 0x12;
	tty.termios.c_cc[VEOF] = 0x04;

	/* An empty screen. */
	for (index = 0U; index < SCREEN_COLUMNS; index++)
		strcpy(cells[index], " ");
	cursor = 0U;
	rows = 0U;
	pending_used = 0U;
	send((const uint8_t *)prompt, strlen(prompt), 0);
}

/* Compares the row, the cursor, the row's number and the line with what they should be. */
static void
expect(
	const char *what,
	const char *row,
	unsigned column,
	unsigned row_number,
	const char *line)
{
	static char shown[SCREEN_COLUMNS * 8U];
	static char edited[TTY_INPUT_MAX + 1U];
	unsigned index;
	size_t length;

	/* The row's text without the blanks at its end. */
	shown[0] = '\0';
	length = 0U;
	for (index = 0U; index < SCREEN_COLUMNS; index++) {
		strcpy(shown + length, cells[index]);
		length += strlen(cells[index]);
	}
	while (length != 0U && shown[length - 1U] == ' ')
		length--;
	shown[length] = '\0';

	/* The line being edited. */
	for (index = 0U; tty.line_used + index < tty.input_used; index++)
		edited[index] = (char)tty.input[(tty.input_tail + tty.line_used + index) % TTY_INPUT_MAX];
	edited[index] = '\0';

	cases++;
	if (strcmp(shown, row) == 0 && cursor == column && rows == row_number && strcmp(edited, line) == 0)
		return;

	printf("FAIL: %s: shows \"%.60s\" cursor %u row %u line of %u bytes; wants \"%.60s\" cursor %u row %u line of %u bytes\n",
	    what, shown, cursor, rows, (unsigned)strlen(edited), row, column, row_number, (unsigned)strlen(line));
	failures++;
}

/* One case on the first row under the default modes. */
static void
check_case(
	const char *what,
	const char *prompt,
	const char *keys,
	const char *row,
	unsigned column,
	const char *line)
{
	start(MODES, OPOST | ONLCR, prompt);
	type(keys, strlen(keys));
	expect(what, row, column, 0U, line);
}

/* A tab goes back to where it began, wherever the line does. */
static void
test_tab(
	void)
{
	check_case("a tab at the start", "", "\t" ERASE, "", 0U, "");
	check_case("a tab after a letter", "", "a\t" ERASE, "a", 1U, "a");
	check_case("a tab of one column", "", "abcdefg\t" ERASE, "abcdefg", 7U, "abcdefg");
	check_case("a tab at a stop", "", "abcdefgh\t" ERASE, "abcdefgh", 8U, "abcdefgh");
	check_case("a tab after a prompt", "name: ", "\t" ERASE, "name:", 6U, "");
	check_case("a tab and a letter after a prompt", "name: ", "ab\tc" ERASE ERASE, "name: ab", 8U, "ab");
	check_case("two tabs", "$ ", "\t\t" ERASE, "$", 8U, "\t");
	check_case("a tab after a wide prompt", HIRAGANA HIRAGANA ": ", "\t" ERASE, HIRAGANA HIRAGANA ":", 6U, "");
	check_case("a tab after a wide letter", "", HIRAGANA "\t" ERASE, HIRAGANA, 2U, HIRAGANA);

	/* The line begins where the end of the line before left the cursor. */
	start(MODES, OPOST | ONLCR, "name: ");
	type("x\n", 2U);
	type("\t" ERASE, 2U);
	tty.line_used = tty.input_used;
	expect("a tab on the next line", "", 0U, 1U, "");

	/* A tab sent as spaces takes the same columns. */
	start(MODES, OPOST | ONLCR | TAB3, "name: ");
	type("a\t" ERASE, 3U);
	expect("a tab of spaces", "name: a", 7U, 0U, "a");
}

/* One key takes back one character, with all its columns. */
static void
test_characters(
	void)
{
	check_case("a letter", "", "ab" ERASE, "a", 1U, "a");
	check_case("a wide character", "", "a" HIRAGANA ERASE, "a", 1U, "a");
	check_case("one of two wide characters", "$ ", HIRAGANA HIRAGANA ERASE, "$ " HIRAGANA, 4U, HIRAGANA);
	check_case("a character of four bytes", "", FACE ERASE, "", 0U, "");
	check_case("a narrow character of two bytes", "", "a" E_ACUTE ERASE, "a", 1U, "a");
	check_case("a wide character and its mark", "", "a" HIRAGANA VOICED ERASE, "a", 1U, "a");
	check_case("a letter and its mark", "", "ae" ACUTE ERASE, "a", 1U, "a");
	check_case("nothing to take back", "$ ", HIRAGANA ERASE ERASE ERASE, "$", 2U, "");

	/* Bytes that are no character go one at a time. */
	start(MODES, OPOST | ONLCR, "");
	type("a\x81\x82" ERASE, 4U);
	cases++;
	if (tty.input_used != 2U) {
		printf("FAIL: a stray byte: %u bytes are left, wants 2\n", tty.input_used);
		failures++;
	}
}

/* A control character has the columns it was echoed with. */
static void
test_controls(
	void)
{
	check_case("a control character", "", "a\x01" ERASE, "a", 1U, "a");
	check_case("a control character before a tab", "", "\x01\t" ERASE, "^A", 2U, "\x01");

	/* Without ECHOCTL it was sent as it is and shows nothing. */
	start(MODES & ~ECHOCTL, OPOST | ONLCR, "");
	type("a", 1U);
	tty_input_append_locked(&tty, 0x01);
	type(ERASE, 1U);
	expect("a control character without ECHOCTL", "a", 1U, 0U, "a");
}

/* A word and a line go back over all their columns at once. */
static void
test_word_and_kill(
	void)
{
	check_case("a word", "$ ", "ab cd" WORD, "$ ab", 5U, "ab ");
	check_case("a wide word", "$ ", "ab " HIRAGANA HIRAGANA WORD, "$ ab", 5U, "ab ");
	check_case("a word before a tab", "$ ", "ab cd\t" WORD, "$ ab", 5U, "ab ");
	check_case("a word after a tab", "$ ", "ab\tcd" WORD, "$ ab", 8U, "ab\t");

	/* ECHOKE wipes the line, and leaves the prompt. */
	start(MODES | ECHOKE, OPOST | ONLCR, "$ ");
	type("a\t" HIRAGANA "\x01" KILL, 7U);
	expect("a line under ECHOKE", "$", 2U, 0U, "");

	/* An empty line after a prompt has nothing to wipe, and stays on its row. */
	start(MODES | ECHOKE, OPOST | ONLCR, "$ ");
	type(KILL, 1U);
	expect("an empty line under ECHOKE", "$", 2U, 0U, "");

	/* A line a program's output came into cannot be wiped where it was. */
	start(MODES | ECHOKE, OPOST | ONLCR, "$ ");
	type("ab", 2U);
	send((const uint8_t *)"done", 4U, 0);
	type(KILL, 1U);
	expect("a disturbed line under ECHOKE", "", 0U, 1U, "");

	/* Without it a new line begins. */
	start(MODES, OPOST | ONLCR, "$ ");
	type("a\t" KILL, 3U);
	expect("a line under ECHOK", "", 0U, 1U, "");
}

/* A line the output of a program has come into is shown again on a row of its own. */
static void
test_disturbed(
	void)
{
	/* The next key that takes back shows what is left. */
	start(MODES, OPOST | ONLCR, "$ ");
	type("ab", 2U);
	send((const uint8_t *)"done", 4U, 0);
	type(ERASE, 1U);
	expect("a letter after a program's output", "a", 1U, 1U, "a");

	/* It is then where the kernel knows it to be. */
	type("\t" ERASE, 2U);
	expect("a tab after the line was shown again", "a", 1U, 1U, "a");

	/* The reprint character does the same without taking back. */
	start(MODES, OPOST | ONLCR, "$ ");
	type("a\tb" REPRINT, 4U);
	expect("the line shown again", "a       b", 9U, 1U, "a\tb");
	type(ERASE ERASE, 2U);
	expect("a tab of the line shown again", "a", 1U, 1U, "a");

	/* A line begun after the output is not disturbed by it. */
	start(MODES, OPOST | ONLCR, "$ ");
	send((const uint8_t *)"done\n$ ", 7U, 0);
	type("ab" ERASE, 3U);
	expect("a line begun after the output", "$ a", 3U, 1U, "a");
}

/* The echo of a long line is whole, or the line is shown again. */
static void
test_long(
	void)
{
	static char keys[MAX_CANON];
	unsigned index;

	/* 64 tabs are 512 columns, the most that is wiped. */
	start(MODES | ECHOKE, OPOST | ONLCR, "");
	for (index = 0U; index < 64U; index++)
		type("\t", 1U);
	type(KILL, 1U);
	expect("512 columns under ECHOKE", "", 0U, 0U, "");

	/* One more is too many: a new line begins, as ECHOK says. */
	start(MODES | ECHOKE, OPOST | ONLCR, "");
	for (index = 0U; index < 65U; index++)
		type("\t", 1U);
	type(KILL, 1U);
	expect("520 columns under ECHOKE", "", 0U, 1U, "");

	/* A word too long to wipe leaves the rest of the line on a new row. */
	memset(keys, 'x', sizeof(keys));
	start(MODES, OPOST | ONLCR, "$ ");
	type("ab ", 3U);
	type(keys, 600U);
	type(WORD, 1U);
	expect("a word of 600 letters", "ab", 3U, 1U, "ab ");
}

/* The bytes of the line being edited. */
static unsigned
line_length(
	void)
{
	return tty.input_used - tty.line_used;
}

/* Whether the line being edited is UTF-8: no character of it is cut. */
static int
line_is_utf8(
	void)
{
	unsigned length;
	unsigned index;
	unsigned more;
	uint8_t byte;

	length = line_length();
	more = 0U;
	for (index = 0U; index < length; index++) {
		byte = tty.input[(tty.input_tail + tty.line_used + index) % TTY_INPUT_MAX];
		if (more != 0U) {
			if ((byte & 0xc0U) != 0x80U)
				return 0;
			more--;
		} else if (byte >= 0xf0U) {
			more = 3U;
		} else if (byte >= 0xe0U) {
			more = 2U;
		} else if (byte >= 0xc0U) {
			more = 1U;
		} else if (byte >= 0x80U) {
			return 0;
		}
	}

	return more == 0U;
}

/* Types one key and keeps its echo, which stays within its room. */
static void
press(
	uint8_t key,
	struct tty_input_result *result)
{
	memset(result, 0, sizeof(*result));
	tty_canonical_byte_locked(&tty, key, 0, result);
	if (result->echo_length > sizeof(result->echo) || tty.input_used > TTY_INPUT_MAX) {
		printf("FAIL: a key writes past its room\n");
		failures++;
	}
}

/* Counts one condition as a case. */
static void
holds(
	const char *what,
	int condition)
{
	cases++;
	if (condition)
		return;

	printf("FAIL: %s\n", what);
	failures++;
}

/* A program never reads a part of a character, however much is taken back. */
static void
test_whole_characters(
	void)
{
	static const char text[] = "a " HIRAGANA E_ACUTE " " FACE ACUTE "b" HIRAGANA VOICED VOICED "\t" ACUTE;
	static struct tty_input_result result;
	unsigned before;
	unsigned key;
	int whole;

	/* One character at a time. */
	start(MODES, OPOST | ONLCR, "$ ");
	type(text, sizeof(text) - 1U);
	whole = line_is_utf8();
	while (line_length() != 0U) {
		before = line_length();
		press(0x7f, &result);
		if (!line_is_utf8() || line_length() >= before)
			whole = 0;
		if (line_length() >= before)
			break;
	}
	holds("the line stays UTF-8 under the erase character", whole);

	/* A word at a time, and the whole line. */
	for (key = 0U; key < 2U; key++) {
		start(MODES | ECHOKE, OPOST | ONLCR, "$ ");
		type(text, sizeof(text) - 1U);
		press((uint8_t)(key == 0U ? 0x17 : 0x15), &result);
		holds("the line stays UTF-8 under the word and kill characters", line_is_utf8());
	}
}

/* Bytes that are no character are each taken back, and nothing before the line is. */
static void
test_stray_bytes(
	void)
{
	static const char stray[] =
	    "\x80\xbf\xc0\xc1\xf5\xff\xe3\x81\xf0\x9f\x98"
	    "\xe0\x80\x80\xed\xa0\x80\xf4\x90\x80\x80\x80\x80\x80\x80\x80\xc3\xe3";
	static struct tty_input_result result;
	unsigned before;
	int each;

	start(MODES, OPOST | ONLCR, "$ ");
	type("x\n", 2U);
	type(stray, sizeof(stray) - 1U);
	each = line_length() == sizeof(stray) - 1U;
	while (line_length() != 0U) {
		before = line_length();
		press(0x7f, &result);
		if (line_length() >= before || before - line_length() > 4U) {
			each = 0;
			break;
		}
	}
	holds("every stray byte is taken back, four at most by a key", each);
	holds("the completed line is untouched", tty.line_used == 2U && tty.input_used == 2U);

	/* A prompt ending in a cut character keeps its columns when an empty line is killed. */
	start(MODES | ECHOKE, OPOST | ONLCR, "$ \xe3");
	type("a" ERASE, 2U);
	press(0x15, &result);
	holds("an empty line after a cut character wipes nothing", result.echo_length == 0U);
	type("ab", 2U);
	press(0x15, &result);
	holds("a line after a cut character wipes its own columns", result.echo_length == 6U);
}

/* A long run of marks and a full line stay within the queue and the echo. */
static void
test_limits(
	void)
{
	static struct tty_input_result result;
	unsigned index;

	/* The keys that fill a line are not drawn: the small screen holds one row. */

	/* One key takes a letter with every mark behind it. */
	start(MODES, OPOST | ONLCR, "$ ");
	type("a", 1U);
	for (index = 0U; index < 2000U; index++)
		type(ACUTE, 2U);
	press(0x7f, &result);
	holds("a letter and two thousand marks go at once", line_length() == 0U);

	/* A line of marks alone empties too. */
	for (index = 0U; index < 2000U; index++)
		type(ACUTE, 2U);
	press(0x7f, &result);
	holds("marks alone go at once", line_length() == 0U);

	/* A full line behind a completed one, so that the queue wraps. */
	start(MODES, OPOST | ONLCR, "$ ");
	for (index = 0U; index < 100U; index++)
		type("x", 1U);
	type("\n", 1U);
	tty.input_tail = (tty.input_tail + tty.input_used) % TTY_INPUT_MAX;
	tty.input_used = 0U;
	tty.line_used = 0U;
	for (index = 0U; index < MAX_CANON; index++)
		press(0x01, &result);
	holds("a line stops at its limit", line_length() == MAX_CANON - 1U);
	press(0x12, &result);
	holds("the echo of a full line is cut to its room", result.echo_length == sizeof(result.echo));
	press(0x7f, &result);
	press(0x17, &result);
	holds("a full line is taken back as a word", line_length() == 0U);
	for (index = 0U; index < MAX_CANON; index++)
		press('\t', &result);
	press(0x15, &result);
	holds("a full line of tabs is killed", line_length() == 0U);
}
