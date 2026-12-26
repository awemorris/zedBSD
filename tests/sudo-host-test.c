/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sudo's parts that work on their arguments: the command line, the
 * prompt and the shell's command text, the environment, the line of the log
 * and SUDO_COMMAND, and the groups of the group file.  The expected values are
 * worked out from the rules, not read from the code's answers.
 *
 *   sudo-host-test WORKDIR
 *
 * The group file is named by sudo_test_group_file, so that groups_read reads
 * files made here in WORKDIR.
 */

#include "userland/base/common/account.h"
#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Each check records the line it stands on; PARSE ends the words of "sudo ..." with NULL. */
#define CHECK(condition) check((condition) != 0, __LINE__, #condition)
#define CHECK_TEXT(actual, expected) check_text((actual), (expected), __LINE__)
#define LINE_IS(record, expected) line_is((record), (expected), __LINE__)
#define PARSE(...) parse(&o, &e, __VA_ARGS__, (char *)NULL)
#define REFUSED(message, ...) \
	do { \
		CHECK(PARSE(__VA_ARGS__) == EINVAL); \
		CHECK_TEXT(e.text, message); \
	} while (0)

/* The group file groups_read is to read; the test points it at its own files. */
const char *sudo_test_group_file = "/nonexistent/group";

/* How many checks ran and how many failed, for the last line. */
static int checks;
static int failures;

/* The argument list the last parse made; the options point into it. */
static char *arguments[512];

static void check(int good, int line, const char *text);
static void check_text(const char *actual, const char *expected, int line);
static int parse(struct sudo_options *options, struct sudo_error *error, ...);
static char *repeat(char byte, size_t count);
static char *join(const char *first, const char *second, const char *third);
static void test_options(void);
static void test_prompt(void);
static void test_shell_text(void);
static void test_environment(void);
static void test_record(void);
static void test_command_text(void);
static void test_groups(const char *work);
static void shell_round_trip(const char *const *words);
static const char *variable(char **variables, const char *name);
static size_t variable_count(char **variables);
static int build(struct sudo_environment_input *input, char **variables, const char **refused);
static struct sudo_environment_input input_of(char *const *caller);
static void write_file(const char *path, const char *text, size_t length);
static void line_is(const struct sudo_record *record, const char *expected, int line);
static int collect(const char *text, const char *name, gid_t *groups, size_t *count);

/* Runs every part's checks. */
int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: sudo-host-test WORKDIR\n");
		return 2;
	}
	test_options();
	test_prompt();
	test_shell_text();
	test_environment();
	test_record();
	test_command_text();
	test_groups(argv[1]);
	printf("sudo-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-host-test: FAIL\n");
		return 1;
	}
	return 0;
}

/* Counts a check, and says where it failed. */
static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* Counts a comparison of texts, and shows both when they differ. */
static void
check_text(const char *actual, const char *expected, int line)
{
	checks++;
	if (actual == NULL || strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL line %d: got '%s' (%zu), expected '%s' (%zu)\n", line,
		    actual == NULL ? "(null)" : actual, actual == NULL ? 0U : strlen(actual), expected, strlen(expected));
	}
}

/* Reads "sudo word..." (ended by NULL) with options_parse. */
static int
parse(struct sudo_options *options, struct sudo_error *error, ...)
{
	va_list list;
	char *word;
	int count;

	arguments[0] = (char *)"sudo";
	count = 1;
	va_start(list, error);
	while ((word = va_arg(list, char *)) != NULL)
		arguments[count++] = word;
	va_end(list);
	arguments[count] = NULL;
	return options_parse(count, arguments, options, error);
}

/* A new string of count bytes of one kind. */
static char *
repeat(char byte, size_t count)
{
	char *text;

	text = malloc(count + 1U);
	if (text == NULL)
		exit(2);
	memset(text, byte, count);
	text[count] = '\0';
	return text;
}

/* A new string of three strings one after another. */
static char *
join(const char *first, const char *second, const char *third)
{
	size_t size;
	char *text;

	size = strlen(first) + strlen(second) + strlen(third) + 1U;
	text = malloc(size);
	if (text == NULL)
		exit(2);
	(void)snprintf(text, size, "%s%s%s", first, second, third);
	return text;
}

/* The command line. */
static void
test_options(void)
{
	struct sudo_options o;
	struct sudo_error e;
	char *many[80];
	char *name;
	char *expected;
	int count;
	int index;

	/* Each option with a command. */
	CHECK(PARSE("-b", "cmd") == 0);
	CHECK(o.background == 1 && o.command != NULL && strcmp(o.command[0], "cmd") == 0 && o.command[1] == NULL);
	CHECK(PARSE("-E", "cmd") == 0 && o.preserve == 1);
	CHECK(PARSE("-g", "video", "cmd") == 0 && strcmp(o.group, "video") == 0 && strcmp(o.command[0], "cmd") == 0);
	CHECK(PARSE("-gvideo", "cmd") == 0 && strcmp(o.group, "video") == 0);
	CHECK(PARSE("-H", "cmd") == 0 && o.set_home == 1 && strcmp(o.command[0], "cmd") == 0 && o.user == NULL);
	CHECK(PARSE("-i") == 0 && o.login == 1 && o.command == NULL);
	CHECK(PARSE("-i", "cmd", "x") == 0 && o.login == 1 && strcmp(o.command[1], "x") == 0);
	CHECK(PARSE("-l") == 0 && o.list == 1 && o.command == NULL);
	CHECK(PARSE("-l", "cmd") == 0 && o.list == 1 && o.command != NULL);
	CHECK(PARSE("-l", "-g", "video", "cmd") == 0 && o.list == 1);
	CHECK(PARSE("-n", "cmd") == 0 && o.noninteractive == 1);
	CHECK(PARSE("-p", "text", "cmd") == 0 && strcmp(o.prompt, "text") == 0);
	CHECK(PARSE("-ptext", "cmd") == 0 && strcmp(o.prompt, "text") == 0);
	CHECK(PARSE("-S", "cmd") == 0 && o.from_stdin == 1);
	CHECK(PARSE("-s") == 0 && o.shell == 1);
	CHECK(PARSE("-s", "cmd") == 0 && o.shell == 1 && strcmp(o.command[0], "cmd") == 0);
	CHECK(PARSE("-u", "kei", "cmd") == 0 && strcmp(o.user, "kei") == 0);
	CHECK(PARSE("-ukei", "cmd") == 0 && strcmp(o.user, "kei") == 0);
	CHECK(PARSE("-u", "#1000", "cmd") == 0 && strcmp(o.user, "#1000") == 0);

	/* Letters together; a value option takes the rest; -pk is the prompt "k". */
	CHECK(PARSE("-pk", "cmd") == 0 && strcmp(o.prompt, "k") == 0 && o.passkey == 0);
	CHECK(PARSE("-Su", "root", "cmd") == 0 && o.from_stdin == 1 && strcmp(o.user, "root") == 0);
	CHECK(PARSE("-nSuroot", "cmd") == 0 && o.noninteractive == 1 && o.from_stdin == 1 && strcmp(o.user, "root") == 0);
	CHECK(PARSE("-u", "a", "-u", "b", "cmd") == 0 && strcmp(o.user, "b") == 0);

	/* The command begins at the first other word; options after it are the command's. */
	CHECK(PARSE("cmd", "-u", "x") == 0 && o.user == NULL && strcmp(o.command[1], "-u") == 0);
	CHECK(PARSE("-") == 0 && strcmp(o.command[0], "-") == 0);
	CHECK(PARSE("--", "-u") == 0 && o.user == NULL && strcmp(o.command[0], "-u") == 0);
	CHECK(PARSE("--", "A=1") == 0 && o.variable_count == 0U && strcmp(o.command[0], "A=1") == 0);
	CHECK(PARSE("A=1", "cmd") == 0 && o.variable_count == 1U && strcmp(o.variables[0], "A=1") == 0 &&
	    strcmp(o.command[0], "cmd") == 0);
	CHECK(PARSE("A=1", "-n", "_x1=", "cmd") == 0 && o.noninteractive == 1 && o.variable_count == 2U &&
	    strcmp(o.variables[1], "_x1=") == 0);
	CHECK(PARSE("1A=x") == 0 && o.variable_count == 0U && strcmp(o.command[0], "1A=x") == 0);
	CHECK(PARSE("=x") == 0 && o.variable_count == 0U);
	CHECK(PARSE("A-B=x") == 0 && o.variable_count == 0U);
	CHECK(PARSE("./A=1") == 0 && o.variable_count == 0U);

	/* -E and variables go with a command, -s or -i. */
	CHECK(PARSE("-E", "-s") == 0);
	CHECK(PARSE("A=1", "-i") == 0 && o.variable_count == 1U);
	REFUSED("", "-E");
	REFUSED("", "A=1");
	REFUSED("", "-g", "video");
	REFUSED("", "-n");
	REFUSED("", "-n", "--");
	REFUSED("", "-b");
	REFUSED("", "-b", "-s");
	REFUSED("", "-u", "kei");

	/* Conflicting options. */
	REFUSED("-s and -i cannot be used together", "-s", "-i");
	REFUSED("-s and -i cannot be used together", "-is", "cmd");
	REFUSED("-l and -b cannot be used together", "-l", "-b", "cmd");
	REFUSED("-l and -E cannot be used together", "-l", "-E", "cmd");
	REFUSED("-l and -s cannot be used together", "-l", "-s");
	REFUSED("-l and -i cannot be used together", "-l", "-i", "cmd");
	REFUSED("-l and VAR=value cannot be used together", "-l", "A=1", "cmd");

	/* -k alone or with what runs or asks, -K alone, -v without anything to run. */
	CHECK(PARSE("-k") == 0 && o.forget == 1 && o.command == NULL);
	CHECK(PARSE("-K") == 0 && o.remove_all == 1);
	CHECK(PARSE("-v") == 0 && o.validate == 1);
	CHECK(PARSE("-k", "cmd") == 0 && o.forget == 1 && strcmp(o.command[0], "cmd") == 0);
	CHECK(PARSE("-ks") == 0 && o.forget == 1 && o.shell == 1);
	CHECK(PARSE("-k", "-i") == 0);
	CHECK(PARSE("-k", "-l") == 0);
	CHECK(PARSE("-kv") == 0);
	CHECK(PARSE("-kn") == 0);
	CHECK(PARSE("-k", "-u", "root") == 0);
	CHECK(PARSE("-vnSk") == 0);
	CHECK(PARSE("-v", "-p", "x") == 0);
	REFUSED("", "-k", "-E");
	REFUSED("", "-k", "A=1");
	REFUSED("", "-k", "-b");
	REFUSED("-K and -b cannot be used together", "-K", "-b");
	REFUSED("-K and -E cannot be used together", "-K", "-E");
	REFUSED("-K and -k cannot be used together", "-k", "-K");
	REFUSED("-K and -l cannot be used together", "-K", "-l");
	REFUSED("-K and -n cannot be used together", "-nK");
	REFUSED("-K and -S cannot be used together", "-K", "-S");
	REFUSED("-K and -s cannot be used together", "-K", "-s");
	REFUSED("-K and -i cannot be used together", "-K", "-i");
	REFUSED("-K and -v cannot be used together", "-K", "-v");
	REFUSED("-K and -g cannot be used together", "-K", "-g", "video");
	REFUSED("-K and -p cannot be used together", "-K", "-p", "x");
	REFUSED("-K and -u cannot be used together", "-K", "-u", "root");
	REFUSED("-K and VAR=value cannot be used together", "-K", "A=1");
	REFUSED("-K and a command cannot be used together", "-K", "cmd");
	REFUSED("-v and -u cannot be used together", "-v", "-u", "root");
	REFUSED("-v and -g cannot be used together", "-v", "-g", "video");
	REFUSED("-v and -b cannot be used together", "-v", "-b");
	REFUSED("-v and -s cannot be used together", "-v", "-s");
	REFUSED("-v and -i cannot be used together", "-v", "-i");
	REFUSED("-v and -l cannot be used together", "-v", "-l");
	REFUSED("-v and -E cannot be used together", "-v", "-E");
	REFUSED("-v and VAR=value cannot be used together", "-v", "A=1");
	REFUSED("-v and a command cannot be used together", "-v", "cmd");
	CHECK(PARSE("-K", "-h") == 0 && o.help == 1);

	/* --passkey goes with what asks for a password, never with -S, -K or -k alone. */
	CHECK(PARSE("--passkey", "cmd") == 0 && o.passkey == 1 && strcmp(o.command[0], "cmd") == 0);
	CHECK(PARSE("cmd") == 0 && o.passkey == 0);
	CHECK(PARSE("--passkey", "-s") == 0 && o.passkey == 1 && o.shell == 1);
	CHECK(PARSE("--passkey", "-i", "cmd") == 0 && o.passkey == 1);
	CHECK(PARSE("-v", "--passkey") == 0 && o.validate == 1 && o.passkey == 1);
	CHECK(PARSE("-l", "--passkey") == 0 && o.passkey == 1);
	CHECK(PARSE("-n", "--passkey", "cmd") == 0 && o.passkey == 1);
	CHECK(PARSE("-k", "--passkey", "cmd") == 0 && o.passkey == 1 && o.forget == 1);
	CHECK(PARSE("-kv", "--passkey") == 0 && o.passkey == 1);
	CHECK(PARSE("--passkey", "-h") == 0 && o.help == 1);
	REFUSED("--passkey and -S cannot be used together", "--passkey", "-S", "cmd");
	REFUSED("--passkey and -S cannot be used together", "-S", "--passkey", "cmd");
	REFUSED("--passkey and -S cannot be used together", "-v", "-S", "--passkey");
	REFUSED("-k and --passkey cannot be used together", "-k", "--passkey");
	REFUSED("-K and --passkey cannot be used together", "-K", "--passkey");

	/* A value missing. */
	REFUSED("option requires an argument -- u", "-u");
	REFUSED("option requires an argument -- g", "-g");
	REFUSED("option requires an argument -- p", "-p");
	REFUSED("option requires an argument -- u", "-nu");

	/* Unknown options, the ones not there yet among them. */
	REFUSED("unknown option -- A", "-A", "cmd");
	REFUSED("unknown option -- Z", "-nZ", "cmd");
	REFUSED("unknown option --passkey=1", "--passkey=1", "cmd");
	REFUSED("unknown option --pass", "--pass", "cmd");
	REFUSED("unknown option --user", "--user", "kei", "cmd");
	REFUSED("unknown option --help=1", "--help=1");
	REFUSED("unknown option --vers", "--vers");

	/* What goes to the terminal has no control character. */
	REFUSED("unknown option -- \\001", "-\001");
	REFUSED("unknown option --\\033x", "--\033x");

	/* A long name that fits the text is shown; one byte longer is left out. */
	name = join("--", repeat('a', 238), "");
	CHECK(PARSE(name) == EINVAL);
	expected = join("unknown option ", name, "");
	CHECK(strlen(expected) == 255U);
	CHECK_TEXT(e.text, expected);
	name = join("--", repeat('a', 239), "");
	REFUSED("unknown option", name);

	/* -h and -V stop the reading; an error before them comes first. */
	CHECK(PARSE("-h") == 0 && o.help == 1);
	CHECK(PARSE("--help") == 0 && o.help == 1);
	CHECK(PARSE("-V") == 0 && o.version == 1);
	CHECK(PARSE("--version") == 0 && o.version == 1);
	CHECK(PARSE("-h", "-Z") == 0 && o.help == 1);
	CHECK(PARSE("-hZ") == 0 && o.help == 1);
	CHECK(PARSE("-V", "--nothing") == 0 && o.version == 1);
	CHECK(PARSE("-s", "-i", "-h") == 0 && o.help == 1);
	CHECK(PARSE("-b", "-V") == 0 && o.version == 1);
	REFUSED("unknown option -- Z", "-Z", "-h");
	REFUSED("unknown option -- Z", "-Zh");
	REFUSED("unknown option --nothing", "--nothing", "--help");
	CHECK(PARSE("cmd", "-h") == 0 && o.help == 0);

	/* 64 variables are taken, a 65th is wrong. */
	for (count = 64; count <= 65; count++) {
		many[0] = (char *)"sudo";
		for (index = 1; index <= count; index++)
			many[index] = (char *)"A=1";
		many[count + 1] = (char *)"cmd";
		many[count + 2] = NULL;
		if (count == 64) {
			CHECK(options_parse(count + 2, many, &o, &e) == 0 && o.variable_count == 64U &&
			    strcmp(o.command[0], "cmd") == 0);
		} else {
			CHECK(options_parse(count + 2, many, &o, &e) == EINVAL);
			CHECK_TEXT(e.text, "too many variables");
		}
	}

	/* No name at all, and only the name. */
	many[0] = NULL;
	CHECK(options_parse(0, many, &o, &e) == EINVAL);
	many[0] = (char *)"sudo";
	many[1] = NULL;
	CHECK(options_parse(1, many, &o, &e) == EINVAL);
	CHECK_TEXT(e.text, "");
}

/* The password's prompt. */
static void
test_prompt(void)
{
	struct sudo_names names;
	char text[SUDO_PROMPT_MAX];
	char *format;
	char *expected;

	names.host = "alpha.example.org";
	names.caller = "kei";
	names.target = "root";

	CHECK(prompt_expand("%u %p %U %h %H %%", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "kei kei root alpha alpha.example.org %");
	CHECK(prompt_expand("end%", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "end%");
	CHECK(prompt_expand("%q %", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "%q %");
	CHECK(prompt_expand("%%u", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "%u");
	CHECK(prompt_expand("", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "");
	CHECK(prompt_expand("[sudo] password for %p: ", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "[sudo] password for kei: ");
	names.host = "beta";
	CHECK(prompt_expand("%h|%H", &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "beta|beta");

	/* 255 bytes fit; the 256th is left off, also in the middle of a name. */
	format = repeat('a', 255);
	CHECK(prompt_expand(format, &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, format);
	CHECK(strlen(text) == 255U);
	format = repeat('a', 256);
	expected = repeat('a', 255);
	CHECK(prompt_expand(format, &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, expected);
	format = join(repeat('a', 253), "%U", "tail");
	expected = join(repeat('a', 253), "ro", "");
	CHECK(prompt_expand(format, &names, text, sizeof(text)) == 0);
	CHECK_TEXT(text, expected);
	CHECK(prompt_expand("x", &names, text, 0U) == EINVAL);
}

/* The command a shell is given. */
static void
test_shell_text(void)
{
	char text[512];
	char *words[4];
	const char *special[] = { "a b", "'", "\"", "\\", "x\ny", "", "\x80\xff", "\xc3\xa9", "*?[", "~", "#c",
		"a=b", ";|&<>()", "tab\there", "`id`", "!", "{a,b}", "\001x", "$\n", NULL };
	const char *one[2];
	const char *plain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-$";
	char every[256];
	char quoted[1024];
	char all[1024];
	size_t used;
	size_t index;
	int byte;

	/* Worked out from the rule: a backslash before all but letters, digits, _, - and $. */
	words[0] = (char *)"echo";
	words[1] = (char *)"a b";
	words[2] = NULL;
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "echo a\\ b");
	words[0] = (char *)"'\"\\";
	words[1] = NULL;
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "\\'\\\"\\\\");
	words[0] = (char *)"$HOME-_9";
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "$HOME-_9");
	words[0] = (char *)"";
	words[1] = (char *)"";
	words[2] = NULL;
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "'' ''");
	words[0] = (char *)"a\nb";
	words[1] = NULL;
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "a'\n'b");
	words[0] = (char *)"\x80.";
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "\\\x80\\.");
	words[0] = NULL;
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "");

	/* A $ before a newline is quoted, so that it does not make $'...' of what follows. */
	words[0] = (char *)"a$\nb";
	words[1] = NULL;
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "a\\$'\n'b");
	words[0] = (char *)"$\n";
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "\\$'\n'");
	words[0] = (char *)"$$\n$";
	CHECK(shell_command_text(words, text, sizeof(text)) == 0);
	CHECK_TEXT(text, "$\\$'\n'$");

	/*
	 * Every byte but the NUL in one word: a newline is quoted, the plain
	 * ones stand for themselves ($ too, "%" following it), and every other
	 * has a backslash before it.
	 */
	used = 0;
	for (byte = 1; byte <= 0xff; byte++) {
		every[byte - 1] = (char)byte;
		if (byte == '\n') {
			memcpy(quoted + used, "'\n'", 3U);
			used += 3U;
		} else if (strchr(plain, byte) != NULL) {
			quoted[used++] = (char)byte;
		} else {
			quoted[used++] = '\\';
			quoted[used++] = (char)byte;
		}
	}
	every[255] = '\0';
	quoted[used] = '\0';
	words[0] = every;
	words[1] = NULL;
	CHECK(shell_command_text(words, all, sizeof(all)) == 0);
	CHECK_TEXT(all, quoted);

	/* The exact room, and one byte less. */
	words[0] = (char *)"a b";
	words[1] = NULL;
	CHECK(shell_command_text(words, text, 5U) == 0);
	CHECK_TEXT(text, "a\\ b");
	CHECK(shell_command_text(words, text, 4U) == E2BIG);
	CHECK_TEXT(text, "");
	words[0] = (char *)"ab";
	words[1] = (char *)"c";
	words[2] = NULL;
	CHECK(shell_command_text(words, text, 5U) == 0);
	CHECK_TEXT(text, "ab c");
	CHECK(shell_command_text(words, text, 3U) == E2BIG);
	CHECK(shell_command_text(words, text, 0U) == E2BIG);

	/* A real shell reads the words back as they were. */
	shell_round_trip(special);
	for (index = 0; special[index] != NULL; index++) {
		one[0] = special[index];
		one[1] = NULL;
		shell_round_trip(one);
	}
}

/* Has /bin/sh print the words of the text made of them, each ended by a NUL. */
static void
shell_round_trip(const char *const *words)
{
	char text[512];
	char script[600];
	char expected[512];
	char actual[512];
	char *copy[32];
	size_t expected_length;
	size_t actual_length;
	ssize_t got;
	int ends[2];
	int status;
	int count;
	pid_t child;

	expected_length = 0;
	for (count = 0; words[count] != NULL; count++) {
		copy[count] = (char *)words[count];
		memcpy(expected + expected_length, words[count], strlen(words[count]) + 1U);
		expected_length += strlen(words[count]) + 1U;
	}
	copy[count] = NULL;
	CHECK(shell_command_text(copy, text, sizeof(text)) == 0);
	(void)snprintf(script, sizeof(script), "printf '%%s\\0' %s", text);
	if (pipe(ends) != 0)
		exit(2);
	child = fork();
	if (child == 0) {
		(void)dup2(ends[1], 1);
		(void)close(ends[0]);
		(void)close(ends[1]);
		(void)setenv("LC_ALL", "C", 1);
		execl("/bin/sh", "sh", "-c", script, (char *)NULL);
		_exit(127);
	}
	(void)close(ends[1]);
	actual_length = 0;
	for (;;) {
		got = read(ends[0], actual + actual_length, sizeof(actual) - actual_length);
		if (got <= 0)
			break;
		actual_length += (size_t)got;
	}
	(void)close(ends[0]);
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	CHECK(actual_length == expected_length && memcmp(actual, expected, expected_length) == 0);
}

/* The value of a variable in the list, or NULL. */
static const char *
variable(char **variables, const char *name)
{
	size_t length;
	size_t index;

	length = strlen(name);
	for (index = 0; variables[index] != NULL; index++) {
		if (strncmp(variables[index], name, length) == 0 && variables[index][length] == '=')
			return variables[index] + length + 1U;
	}
	return NULL;
}

/* How many variables the list holds. */
static size_t
variable_count(char **variables)
{
	size_t count;

	for (count = 0; variables[count] != NULL; count++)
		;
	return count;
}

/* A request for root's /bin/id by kei. */
static struct sudo_environment_input
input_of(char *const *caller)
{
	struct sudo_environment_input input;

	memset(&input, 0, sizeof(input));
	input.caller = caller;
	input.home = "/root";
	input.shell = "/bin/sh";
	input.user = "root";
	input.path = ACCOUNT_SECURE_PATH;
	input.all_commands = 1;
	input.sudo_user = "kei";
	input.sudo_uid = 1000;
	input.sudo_gid = 1001;
	input.sudo_command = "/bin/id";
	return input;
}

/* Builds into the room sudo gives a command's environment. */
static int
build(struct sudo_environment_input *input, char **variables, const char **refused)
{
	static char storage[SUDO_ENVIRONMENT_STORAGE];

	return sudo_environment_build(input, storage, sizeof(storage), variables, SUDO_ENVIRONMENT_MAX + 1U, refused);
}

/* The command's environment. */
static void
test_environment(void)
{
	static char *variables[SUDO_ENVIRONMENT_MAX + 1U];
	char *caller[] = { "TERM=xterm", "LANG=C.UTF-8", "LC_ALL=../x", "LANGUAGE=%s", "COLORTERM=truecolor",
		"LC_CTYPE=en_US.UTF-8", "TZ=Asia/Tokyo", "SECRET=1", "HOME=/home/kei", "PATH=/evil", "LD_PRELOAD=x",
		"DISPLAY=:0", "SUDO_USER=fake", NULL };
	char *preserved[] = { "DISPLAY=1", "XAUTHORITY=1", "WAYLAND_DISPLAY=1", "XDG_RUNTIME_DIR=/run/user/1000",
		"XDG_SESSION_TYPE=1", "XDG_CURRENT_DESKTOP=1", "EDITOR=/usr/bin/vi", "VISUAL=1", "PAGER=1",
		"LS_COLORS=1", "NO_COLOR=1", "COLUMNS=80", "LINES=24", "SSH_AUTH_SOCK=/tmp/a", "SSH_CONNECTION=1",
		"SSH_CLIENT=1", "SSH_TTY=/dev/pts/0", "http_proxy=http://p/", "https_proxy=1", "ftp_proxy=1",
		"no_proxy=1", "HTTP_PROXY=1", "HTTPS_PROXY=1", "FTP_PROXY=1", "NO_PROXY=1", "FOO=a\tb",
		"a-b=1", "SUDO_EDITOR=ed", "HOME=/home/kei", "SHELL=/bin/ksh", "PATH=/evil", "USER=kei", "LOGNAME=kei",
		"SUDO_UID=0", "TERM=() {", "LANG=a/b", NULL };
	const char *dropped[] = { "TZ=/etc/x", "TZ=:x", "TZ=a/../b", "TZ=..", "TZ=A B", "LANG=%s", "LANG=a/b",
		"LC_ALL=../x", "LC_MESSAGES=/x", "TERM=a\033b", "TERM=a\177", "LANG=a\nb", "COLORTERM=a\tb",
		"TERM=a\037", "TERM=() { :; }", "LANG=()", "COLORTERM=()x", "TZ=()", "LC_ALL=()",
		"LC_A\nB=1", "LC_a-b=1", "LC_A B=1", "LC_A.B=1", "LC_\303\251=1", NULL };
	const char *left_out[] = { "LD_PRELOAD=x", "LD_=1", "IFS=", "ENV=x", "BASH_ENV=x", "SHELLOPTS=x",
		"BASHOPTS=x", "PS4=x", "CDPATH=x", "GLOBIGNORE=x", "BASH_FUNC_x%%=() { :; }", "A=(){", "B=()", "=x", NULL };
	const char *any[] = { "LD_PRELOAD=x", "IFS=", "ENV=x", "BASH_ENV=x", "PS4=x", "A=(){", "SUDO_X=1", NULL };
	const char *expected[] = { "HOME=/root", "SHELL=/bin/sh", "USER=root", "LOGNAME=root",
		("PATH=" ACCOUNT_SECURE_PATH), "SUDO_USER=kei", "SUDO_UID=1000", "SUDO_GID=1001",
		"SUDO_COMMAND=/bin/id" };
	struct sudo_environment_input input;
	char *twice[] = { "TERM=first", "TERM=second", "LANG=%x", "LANG=C", "TERMINFO=x", "TZ", "=x",
		"LC_A=1", "LC_A=2", NULL };
	const char *others[] = { "LD_PRELOAD=x", "SUDO_UID=0", "LANG=a/b", "FOO=1", "DISPLAY=:0", "PATH=/x", "TERM=a\033", "TZ=:x", "TERM=()", NULL };
	const char *names[] = { "LD_PRELOAD", "SUDO_UID", "LANG", "FOO", "DISPLAY", "PATH", "TERM", "TZ", "TERM" };
	char *longer[] = { "LC_AB=1", "LC_A=2", NULL };
	char command[SUDO_COMMAND_TEXT_MAX];
	char *huge[2];
	const char *refused;
	const char *assigned[4];
	char *one[3];
	char *big;
	char **lc;
	char *lc_text;
	char storage[1024];
	char *small[16];
	size_t need;
	size_t index;
	size_t name_end;
	int error;
	int count;

	/* The usual command: what is kept, the target's, then SUDO_* last. */
	input = input_of(caller);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "TERM"), "xterm");
	CHECK_TEXT(variable(variables, "LANG"), "C.UTF-8");
	CHECK_TEXT(variable(variables, "COLORTERM"), "truecolor");
	CHECK_TEXT(variable(variables, "LC_CTYPE"), "en_US.UTF-8");
	CHECK_TEXT(variable(variables, "TZ"), "Asia/Tokyo");
	CHECK_TEXT(variable(variables, "HOME"), "/root");
	CHECK_TEXT(variable(variables, "SHELL"), "/bin/sh");
	CHECK_TEXT(variable(variables, "USER"), "root");
	CHECK_TEXT(variable(variables, "LOGNAME"), "root");
	CHECK_TEXT(variable(variables, "PATH"), ACCOUNT_SECURE_PATH);
	CHECK_TEXT(variable(variables, "SUDO_USER"), "kei");
	CHECK_TEXT(variable(variables, "SUDO_UID"), "1000");
	CHECK_TEXT(variable(variables, "SUDO_GID"), "1001");
	CHECK_TEXT(variable(variables, "SUDO_COMMAND"), "/bin/id");
	CHECK(variable(variables, "LC_ALL") == NULL && variable(variables, "LANGUAGE") == NULL);
	CHECK(variable(variables, "SECRET") == NULL && variable(variables, "LD_PRELOAD") == NULL);
	CHECK(variable(variables, "DISPLAY") == NULL);
	CHECK(variable_count(variables) == 14U);
	count = (int)variable_count(variables);
	CHECK(strncmp(variables[count - 4], "SUDO_USER=", 10) == 0 && strncmp(variables[count - 3], "SUDO_UID=", 9) == 0 &&
	    strncmp(variables[count - 2], "SUDO_GID=", 9) == 0 && strncmp(variables[count - 1], "SUDO_COMMAND=", 13) == 0);
	CHECK(refused == NULL);

	/* Values that could mislead a program are dropped. */
	for (index = 0; dropped[index] != NULL; index++) {
		one[0] = (char *)dropped[index];
		one[1] = NULL;
		input = input_of(one);
		CHECK(build(&input, variables, &refused) == 0);
		CHECK(variable_count(variables) == 9U);
	}

	/* Bytes of 0x80 and above stay, and so do parentheses that do not begin a value. */
	one[0] = "TERM=a\200\377";
	one[1] = NULL;
	input = input_of(one);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "TERM"), "a\200\377");
	one[0] = "TERM=(x)";
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "TERM"), "(x)");
	one[0] = "EDITOR=() {";
	input.preserve = 1;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "EDITOR") == NULL);

	/* A name of 64 bytes comes along; one of 65 does not. */
	big = join("LC_", repeat('A', 61), "=C");
	one[0] = big;
	input = input_of(one);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable_count(variables) == 9U + 1U);
	big = join("LC_", repeat('A', 62), "=C");
	one[0] = big;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable_count(variables) == 9U);

	/* A name that begins another's is a name of its own. */
	input = input_of(longer);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "LC_AB"), "1");
	CHECK_TEXT(variable(variables, "LC_A"), "2");
	CHECK(variable_count(variables) == 9U + 2U);
	input = input_of(NULL);
	assigned[0] = "HOMEX=1";
	assigned[1] = "HOME=/h";
	assigned[2] = "HOM=2";
	input.variables = assigned;
	input.variable_count = 3U;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "HOMEX"), "1");
	CHECK_TEXT(variable(variables, "HOME"), "/h");
	CHECK_TEXT(variable(variables, "HOM"), "2");
	CHECK(variable_count(variables) == 9U + 2U);

	/* A value sudo itself sets must be there. */
	input = input_of(NULL);
	input.home = NULL;
	CHECK(build(&input, variables, &refused) == EINVAL);
	input = input_of(NULL);
	input.sudo_command = NULL;
	CHECK(build(&input, variables, &refused) == EINVAL);

	/* A time zone may name a region with a slash. */
	one[0] = "TZ=Europe/Paris";
	one[1] = NULL;
	input = input_of(one);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "TZ"), "Europe/Paris");

	/* The longest value: 1024 bytes of an always kept one. */
	big = join("TERM=", repeat('a', 1024), "");
	one[0] = big;
	input = input_of(one);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "TERM") != NULL && strlen(variable(variables, "TERM")) == 1024U);
	big = join("TERM=", repeat('a', 1025), "");
	one[0] = big;
	input = input_of(one);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "TERM") == NULL);

	/* -E's others may be longer than that; the always kept ones stay at 1024. */
	big = join("LS_COLORS=", repeat('a', 5000), "");
	one[0] = big;
	input = input_of(one);
	input.preserve = 1;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "LS_COLORS") != NULL && strlen(variable(variables, "LS_COLORS")) == 5000U);
	big = join("TERM=", repeat('a', 1025), "");
	one[0] = big;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "TERM") == NULL);
	/* -E keeps the caller's, home and shell too; the name, the PATH and SUDO_* are sudo's all the same. */
	input = input_of(preserved);
	input.preserve = 1;
	CHECK(build(&input, variables, &refused) == 0);
	for (index = 0; index < 30U; index++) {
		name_end = strcspn(preserved[index], "=");
		big = join(preserved[index], "", "");
		big[name_end] = '\0';
		CHECK_TEXT(variable(variables, big), preserved[index] + name_end + 1U);
	}
	CHECK_TEXT(variable(variables, "PATH"), ACCOUNT_SECURE_PATH);
	CHECK_TEXT(variable(variables, "USER"), "root");
	CHECK_TEXT(variable(variables, "LOGNAME"), "root");
	CHECK_TEXT(variable(variables, "SUDO_UID"), "1000");
	CHECK(variable(variables, "TERM") == NULL && variable(variables, "LANG") == NULL);
	CHECK(variable_count(variables) == 28U + 9U);

	/* -H asks for the target's home; -i starts anew. */
	input.set_home = 1;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "HOME"), "/root");
	CHECK_TEXT(variable(variables, "SHELL"), "/bin/ksh");
	input.set_home = 0;
	input.login = 1;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "HOME"), "/root");
	CHECK(variable_count(variables) == 9U);
	input.login = 0;

	/* Without a home of the caller's the target's stands. */
	for (index = 0; left_out[index] != NULL; index++) {
		one[0] = (char *)left_out[index];
		one[1] = NULL;
		input.caller = one;
		CHECK(build(&input, variables, &refused) == 0);
		CHECK_TEXT(variable(variables, "HOME"), "/root");
		CHECK(variable_count(variables) == 9U);
	}
	input.caller = preserved;
	input.preserve = 0;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable_count(variables) == 9U);
	input.preserve = 1;
	input.all_commands = 0;
	refused = "x";
	CHECK(build(&input, variables, &refused) == EPERM);
	CHECK(refused == NULL);

	/* The first of a name counts, even when it is dropped; words without "=" are no variables. */
	input = input_of(twice);
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "TERM"), "first");
	CHECK(variable(variables, "LANG") == NULL && variable(variables, "TZ") == NULL);
	CHECK_TEXT(variable(variables, "LC_A"), "1");
	CHECK(variable_count(variables) == 9U + 2U);

	/* VAR=value with ALL: any name, any value; a later one wins. */
	input = input_of(caller);
	assigned[0] = "FOO=bar";
	assigned[1] = "PATH=/x";
	assigned[2] = "TERM=a/b";
	assigned[3] = "HOME=/h";
	input.variables = assigned;
	input.variable_count = 4U;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "FOO"), "bar");
	CHECK_TEXT(variable(variables, "PATH"), "/x");
	CHECK_TEXT(variable(variables, "TERM"), "a/b");
	CHECK_TEXT(variable(variables, "HOME"), "/h");
	CHECK(variable_count(variables) == 14U + 1U);
	big = join("BIG=", repeat('a', 5000), "");
	assigned[0] = big;
	assigned[1] = "A=1";
	assigned[2] = "A=2";
	assigned[3] = "E=";
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "BIG") != NULL && strlen(variable(variables, "BIG")) == 5000U);
	CHECK_TEXT(variable(variables, "A"), "2");
	CHECK_TEXT(variable(variables, "E"), "");
	CHECK(variable_count(variables) == 14U + 3U);
	assigned[0] = "LDX=1";
	assigned[1] = "ENVX=1";
	assigned[2] = "C=(x";
	input.variable_count = 3U;
	CHECK(build(&input, variables, &refused) == 0);

	/* So may the loader's, the shell's and a function; SUDO_UID stays sudo's.  A word without "=" is refused. */
	for (index = 0; any[index] != NULL; index++) {
		assigned[0] = any[index];
		assigned[1] = "SUDO_UID=0";
		input = input_of(NULL);
		input.variables = assigned;
		input.variable_count = 2U;
		CHECK(build(&input, variables, &refused) == 0);
		CHECK_TEXT(variable(variables, "SUDO_UID"), "1000");
		CHECK(variable_count(variables) == 9U + 1U);
	}
	assigned[0] = "NOSIGN";
	input.variable_count = 1U;
	CHECK(build(&input, variables, &refused) == EPERM);
	CHECK_TEXT(refused, "NOSIGN");

	/* Without ALL only the always kept names, with the caller's rules for values. */
	input = input_of(caller);
	input.all_commands = 0;
	assigned[0] = "TERM=vt100";
	assigned[1] = "LC_X=C";
	assigned[2] = "TZ=Asia/Tokyo";
	input.variables = assigned;
	input.variable_count = 3U;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK_TEXT(variable(variables, "TERM"), "vt100");
	CHECK_TEXT(variable(variables, "LC_X"), "C");
	for (index = 0; others[index] != NULL; index++) {
		assigned[0] = others[index];
		input.variable_count = 1U;
		refused = NULL;
		CHECK(build(&input, variables, &refused) == EPERM);
		CHECK_TEXT(refused, names[index]);
	}
	big = join("TERM=", repeat('a', 1025), "");
	assigned[0] = big;
	CHECK(build(&input, variables, &refused) == EPERM);
	big = join("TERM=", repeat('a', 1024), "");
	assigned[0] = big;
	CHECK(build(&input, variables, &refused) == 0);

	/* The list holds nine variables in ten slots; nine slots are too few. */
	input = input_of(NULL);
	CHECK(sudo_environment_build(&input, storage, sizeof(storage), small, 10U, &refused) == 0);
	CHECK(variable_count(small) == 9U);
	CHECK(sudo_environment_build(&input, storage, sizeof(storage), small, 9U, &refused) == E2BIG);
	CHECK(sudo_environment_build(&input, storage, sizeof(storage), small, 0U, &refused) == E2BIG);

	/* The room of the strings: each "NAME=value" and its end. */
	need = 0;
	for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++)
		need += strlen(expected[index]) + 1U;
	CHECK(sudo_environment_build(&input, storage, need, small, 16U, &refused) == 0);
	CHECK(sudo_environment_build(&input, storage, need - 1U, small, 16U, &refused) == E2BIG);

	/*
	 * A refusal whose name cannot be kept does not fit either.  The
	 * command line's variables come before SUDO_*, so only HOME to PATH are
	 * in the room then.
	 */
	need = 0;
	for (index = 0; index < 5U; index++)
		need += strlen(expected[index]) + 1U;
	assigned[0] = "IFS=x";
	input.all_commands = 0;
	input.variables = assigned;
	input.variable_count = 1U;
	CHECK(sudo_environment_build(&input, storage, need + 3U, small, 16U, &refused) == E2BIG);
	CHECK(sudo_environment_build(&input, storage, need + 4U, small, 16U, &refused) == EPERM);
	CHECK_TEXT(refused, "IFS");

	/* 256 variables fit, 257 do not. */
	for (count = 247; count <= 248; count++) {
		lc = calloc((size_t)count + 1U, sizeof(*lc));
		if (lc == NULL)
			exit(2);
		for (index = 0; index < (size_t)count; index++) {
			lc_text = malloc(32U);
			if (lc_text == NULL)
				exit(2);
			(void)snprintf(lc_text, 32U, "LC_%zu=C", index);
			lc[index] = lc_text;
		}
		input = input_of(lc);
		error = build(&input, variables, &refused);
		if (count == 247) {
			CHECK(error == 0 && variable_count(variables) == 256U);
		} else {
			CHECK(error == E2BIG);
		}
	}

	/* A command of 200 KiB: SUDO_COMMAND is cut to 4095 bytes and the environment fits. */
	huge[0] = repeat('a', 200U * 1024U);
	huge[1] = NULL;
	command_text("/bin/rm", huge, command, sizeof(command));
	CHECK(strlen(command) == 4095U);
	input = input_of(caller);
	input.sudo_command = command;
	CHECK(build(&input, variables, &refused) == 0);
	CHECK(variable(variables, "SUDO_COMMAND") != NULL && strlen(variable(variables, "SUDO_COMMAND")) == 4095U);
}

/* Checks the line of a record against the expected one. */
static void
line_is(const struct sudo_record *record, const char *expected, int line)
{
	char text[SUDO_RECORD_MAX];

	record_text(record, text, sizeof(text));
	check_text(text, expected, line);
}

/* The line of the log. */
static void
test_record(void)
{
	static char text[SUDO_RECORD_MAX];
	struct sudo_record record;
	const char *variables[2] = { "A=secret", "B=x y" };
	const char *long_variables[64];
	char *args[4];
	char *prefix;
	char *expected;
	char *arg;
	char *directory;
	char joined[4096];
	size_t length;
	size_t index;
	char small[8];
	char *name;

	memset(&record, 0, sizeof(record));
	record.caller = "kei";
	record.terminal = "/dev/pts/1";
	record.directory = "/home/kei";
	record.target = "root";
	record.method = "password";
	record.path = "/bin/ls";
	args[0] = "-l";
	args[1] = NULL;
	record.arguments = args;
	LINE_IS(&record, "kei : TTY=/dev/pts/1 ; PWD=/home/kei ; USER=root ; METHOD=password ; COMMAND=/bin/ls -l");

	/* -g and the names of the variables, no value of theirs. */
	record.group = "video";
	record.variables = variables;
	record.variable_count = 2U;
	LINE_IS(&record, "kei : TTY=/dev/pts/1 ; PWD=/home/kei ; USER=root ; GROUP=video ; ENV=A B ; METHOD=password"
	    " ; COMMAND=/bin/ls -l");

	/* A refusal; what is not known is "?", what is NULL else is left out. */
	memset(&record, 0, sizeof(record));
	record.refused = "not in wheel";
	record.caller = "bob";
	record.path = "/bin/ls";
	LINE_IS(&record, "bob : refused (not in wheel) ; TTY=? ; PWD=? ; USER=? ; COMMAND=/bin/ls");
	record.refused = "account locked or expired";
	record.terminal = "none";
	record.directory = "/";
	record.target = "root";
	record.path = NULL;
	args[0] = "x";
	args[1] = NULL;
	record.arguments = args;
	LINE_IS(&record, "bob : refused (account locked or expired) ; TTY=none ; PWD=/ ; USER=root");

	/* Control characters and backslashes of any field cannot begin a line. */
	memset(&record, 0, sizeof(record));
	record.caller = "k\ni";
	record.terminal = "t\033";
	record.directory = "/a\nb";
	record.target = "r\\";
	record.path = "/bin/x";
	args[0] = "a\nb\033\177\\";
	args[1] = "\xc3\xa9\tz";
	args[2] = NULL;
	record.arguments = args;
	LINE_IS(&record, "k\\012i : TTY=t\\033 ; PWD=/a\\012b ; USER=r\\134 ; COMMAND=/bin/x a\\012b\\033\\177\\134"
	    " \xc3\xa9\\011z");

	/*
	 * In the terminal, the directory, the command and its arguments a space
	 * is \040 and an empty word '', so that none passes for another field.
	 */
	memset(&record, 0, sizeof(record));
	record.caller = "kei";
	record.terminal = "t t";
	record.directory = "/tmp/x ; USER=bob";
	record.target = "root";
	record.path = "/bin/my prog";
	record.arguments = args;
	args[0] = "a b";
	args[1] = "";
	args[2] = NULL;
	LINE_IS(&record, "kei : TTY=t\\040t ; PWD=/tmp/x\\040;\\040USER=bob ; USER=root ; COMMAND=/bin/my\\040prog"
	    " a\\040b ''");

	/* 0x1f is escaped, 0x80 and above are not; so is a reason. */
	record.terminal = NULL;
	record.directory = NULL;
	record.path = "/bin/x";
	args[0] = "\037\200\377";
	args[1] = NULL;
	LINE_IS(&record, "kei : TTY=? ; PWD=? ; USER=root ; COMMAND=/bin/x \\037\200\377");
	record.refused = "a\nb\\";
	record.path = NULL;
	LINE_IS(&record, "kei : refused (a\\012b\\134) ; TTY=? ; PWD=? ; USER=root");

	/* The directory's spaces count four bytes each in its 200. */
	memset(&record, 0, sizeof(record));
	record.caller = "kei";
	record.target = "root";
	record.directory = join("/", repeat(' ', 49), "");
	prefix = join("/", "", "");
	for (index = 0; index < 49U; index++)
		prefix = join(prefix, "\\040", "");
	expected = join("kei : TTY=? ; PWD=", prefix, " ; USER=root");
	LINE_IS(&record, expected);
	record.directory = join("/", repeat(' ', 50), "");
	expected = join("kei : TTY=? ; PWD=", prefix, "... ; USER=root");
	LINE_IS(&record, expected);

	/* A line of 767 bytes is whole; one more is cut to "..." at 767. */
	memset(&record, 0, sizeof(record));
	record.caller = "kei";
	record.target = "root";
	record.path = "/bin/x";
	record.arguments = args;
	prefix = "kei : TTY=? ; PWD=? ; USER=root ; COMMAND=/bin/x ";
	length = strlen(prefix);
	arg = repeat('a', 767U - length);
	args[0] = arg;
	args[1] = NULL;
	expected = join(prefix, arg, "");
	CHECK(strlen(expected) == 767U);
	LINE_IS(&record, expected);
	args[0] = repeat('a', 768U - length);
	expected = join(prefix, repeat('a', 764U - length), "...");
	CHECK(strlen(expected) == 767U);
	LINE_IS(&record, expected);

	/* A cut never splits \ooo: an escape that would pass 764 is left out whole. */
	args[0] = join(repeat('a', 762U - length), "\n", repeat('b', 10));
	expected = join(prefix, repeat('a', 762U - length), "...");
	LINE_IS(&record, expected);
	args[0] = join(repeat('a', 760U - length), "\n", repeat('b', 10));
	expected = join(prefix, repeat('a', 760U - length), "\\012...");
	CHECK(strlen(expected) == 767U);
	LINE_IS(&record, expected);

	/* The directory takes 200 bytes at most, "..." among them. */
	args[0] = "-l";
	args[1] = NULL;
	directory = join("/", repeat('a', 199), "");
	record.directory = directory;
	expected = join("kei : TTY=? ; PWD=", directory, " ; USER=root ; COMMAND=/bin/x -l");
	LINE_IS(&record, expected);
	record.directory = join("/", repeat('a', 200), "");
	expected = join("kei : TTY=? ; PWD=", join("/", repeat('a', 196), "..."), " ; USER=root ; COMMAND=/bin/x -l");
	LINE_IS(&record, expected);
	record.directory = join(join("/", repeat('a', 194), "\n"), repeat('b', 10), "");
	expected = join("kei : TTY=? ; PWD=", join("/", repeat('a', 194), "..."), " ; USER=root ; COMMAND=/bin/x -l");
	LINE_IS(&record, expected);

	/* A long directory and a long command: the fields before the command stay. */
	record.directory = join("/", repeat('d', 2000), "");
	record.method = "password";
	args[0] = repeat('c', 2000);
	args[1] = NULL;
	record_text(&record, text, sizeof(text));
	CHECK(strlen(text) == 767U);
	CHECK(strstr(text, "kei : TTY=? ; PWD=/ddd") == text);
	CHECK(strstr(text, "... ; USER=root ; METHOD=password ; COMMAND=/bin/x cccc") != NULL);
	CHECK(strcmp(text + 764, "...") == 0);

	/* The names of the variables are cut at 200 bytes, so METHOD and COMMAND stay. */
	joined[0] = '\0';
	for (index = 0; index < 64U; index++) {
		name = malloc(64U);
		if (name == NULL)
			exit(2);
		(void)snprintf(name, 64U, "VARIABLE_WITH_A_LONG_NAME_%02zu=secret", index);
		long_variables[index] = name;
		(void)snprintf(joined + strlen(joined), sizeof(joined) - strlen(joined), "%sVARIABLE_WITH_A_LONG_NAME_%02zu",
		    index == 0U ? "" : " ", index);
	}
	memset(&record, 0, sizeof(record));
	record.caller = "kei";
	record.target = "root";
	record.path = "/bin/x";
	record.method = "password";
	record.variables = long_variables;
	record.variable_count = 64U;
	joined[197] = '\0';
	expected = join("kei : TTY=? ; PWD=? ; USER=root ; ENV=", joined, "... ; METHOD=password ; COMMAND=/bin/x");
	LINE_IS(&record, expected);
	record.variable_count = 1U;
	long_variables[0] = join(repeat('V', 200), "=s", "");
	expected = join("kei : TTY=? ; PWD=? ; USER=root ; ENV=", repeat('V', 200), " ; METHOD=password ; COMMAND=/bin/x");
	LINE_IS(&record, expected);
	long_variables[0] = join(repeat('V', 201), "=s", "");
	expected = join("kei : TTY=? ; PWD=? ; USER=root ; ENV=", repeat('V', 197), "... ; METHOD=password ; COMMAND=/bin/x");
	LINE_IS(&record, expected);
	long_variables[0] = join(repeat('V', 1000), "=s", "");
	LINE_IS(&record, expected);

	/* text_escape: the exact room, and one byte less. */
	CHECK(text_escape("a\nb", small, 7U) == 0);
	CHECK_TEXT(small, "a\\012b");
	CHECK(text_escape("a\nb", small, 6U) == E2BIG);
	CHECK_TEXT(small, "");
	CHECK(text_escape("a b", small, 4U) == 0);
	CHECK_TEXT(small, "a b");
	CHECK(text_escape("", small, 1U) == 0);
	CHECK(text_escape("", small, 0U) == E2BIG);
}

/* SUDO_COMMAND. */
static void
test_command_text(void)
{
	char text[SUDO_COMMAND_TEXT_MAX];
	char *args[3];
	char *expected;

	args[0] = "-c";
	args[1] = "a\nb\\";
	args[2] = NULL;
	command_text("/bin/sh", args, text, sizeof(text));
	CHECK_TEXT(text, "/bin/sh -c a\nb\\");
	command_text("/bin/sh", NULL, text, sizeof(text));
	CHECK_TEXT(text, "/bin/sh");

	/* "/bin/x " is 7 bytes: 4095 fit, one more is cut with "..." at 4095. */
	args[0] = repeat('a', 4095U - 7U);
	args[1] = NULL;
	command_text("/bin/x", args, text, sizeof(text));
	expected = join("/bin/x ", args[0], "");
	CHECK(strlen(text) == 4095U);
	CHECK_TEXT(text, expected);
	args[0] = repeat('a', 4096U - 7U);
	command_text("/bin/x", args, text, sizeof(text));
	expected = join("/bin/x ", repeat('a', 4092U - 7U), "...");
	CHECK(strlen(text) == 4095U);
	CHECK_TEXT(text, expected);
}

/* Writes a file of the test's own, whole. */
static void
write_file(const char *path, const char *text, size_t length)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL || fwrite(text, 1U, length, file) != length || fclose(file) != 0) {
		fprintf(stderr, "cannot write %s\n", path);
		exit(2);
	}
}

/* The groups of name in text, with 16 slots. */
static int
collect(const char *text, const char *name, gid_t *groups, size_t *count)
{
	return groups_collect(text, strlen(text), name, 1000, groups, 16U, count);
}

/* The groups of the group file, from a text and from a file. */
static void
test_groups(const char *work)
{
	static const char good[] = "root:x:0:\nwheel:x:10:kei,bob\nvideo:x:44:alice,kei\n#c:x:99:kei\n\n"
		"bad:x:5\nstaff:x:50:keiko\nlast:x:60:kei";
	gid_t groups[32];
	char *long_line;
	char *many;
	char *file;
	char *padded;
	size_t count;
	size_t length;
	size_t index;
	size_t used;

	/* The primary group first; comments, empty lines and short lines name no one. */
	CHECK(collect(good, "kei", groups, &count) == 0);
	CHECK(count == 4U && groups[0] == 1000 && groups[1] == 10 && groups[2] == 44 && groups[3] == 60);

	/* A name is the whole member: kei is not keiko, keiko is not kei. */
	CHECK(collect("a:x:7:keiko\nb:x:8:ke\n", "kei", groups, &count) == 0 && count == 1U);
	CHECK(collect("a:x:7:kei\n", "keiko", groups, &count) == 0 && count == 1U);

	/* Each group once, the primary one too. */
	CHECK(collect("users:x:1000:kei\na:x:10:kei\nb:x:10:kei,kei\n", "kei", groups, &count) == 0);
	CHECK(count == 2U && groups[0] == 1000 && groups[1] == 10);

	/* Lines that are not of four fields, or whose ID is not a number, are passed over. */
	CHECK(collect("a:x:7:kei:extra\nb:x:abc:kei\nc:x::kei\nd:x:-1:kei\ne:x:4294967296:kei\nf:x:8x:kei\n"
	    "g:x:9\nh\n:\n", "kei", groups, &count) == 0 && count == 1U);
	/* The largest ID is 4294967294; a sign, a space and larger numbers make no ID. */
	CHECK(collect("m:x:4294967294:kei\n", "kei", groups, &count) == 0 && count == 2U && groups[1] == (gid_t)4294967294U);
	CHECK(collect("m:x:4294967295:kei\n", "kei", groups, &count) == 0 && count == 1U);
	CHECK(collect("a:x:+7:kei\nb:x:-7:kei\nc:x: 7:kei\nd:x:7 :kei\ne:x:42949672950:kei\n"
	    "f:x:99999999999999999999:kei\n", "kei", groups, &count) == 0 && count == 1U);

	/* A field of 31 digits is read; one of 32 is not an ID. */
	CHECK(collect("a:x:0000000000000000000000000000007:kei\n", "kei", groups, &count) == 0 && count == 2U &&
	    groups[1] == 7);
	CHECK(collect("a:x:00000000000000000000000000000007:kei\n", "kei", groups, &count) == 0 && count == 1U);

	/* No name is not the empty member. */
	CHECK(collect("a:x:7:,kei\nb:x:8:kei,,bob\n", "", groups, &count) == 0 && count == 1U && groups[0] == 1000);

	/* A carriage return ends the members, as the C library reads them. */
	CHECK(collect("w:x:7:kei\r\n", "kei", groups, &count) == 0 && count == 2U && groups[1] == 7);
	CHECK(collect("w:x:7:kei\r,bob\n", "bob", groups, &count) == 0 && count == 1U);

	/* A line longer than 1024 bytes is one line: the member at its end counts. */
	long_line = join("big:x:77:", repeat('a', 3000), ",kei\n");
	CHECK(strlen(long_line) > 1024U);
	CHECK(collect(long_line, "kei", groups, &count) == 0 && count == 2U && groups[1] == 77);

	/* 16 groups, the primary among them, fit; 17 do not. */
	many = malloc(2048U);
	if (many == NULL)
		exit(2);
	used = 0;
	for (index = 1; index <= 15U; index++)
		used += (size_t)snprintf(many + used, 2048U - used, "g%zu:x:%zu:kei\n", index, index);
	CHECK(collect(many, "kei", groups, &count) == 0 && count == 16U && groups[15] == 15);
	used += (size_t)snprintf(many + used, 2048U - used, "g16:x:16:kei\n");
	CHECK(collect(many, "kei", groups, &count) == E2BIG && count == 0U);
	CHECK(groups_collect("", 0U, "kei", 5, groups, 1U, &count) == 0 && count == 1U && groups[0] == 5);
	CHECK(groups_collect("", 0U, "kei", 5, groups, 0U, &count) == E2BIG && count == 0U);

	/* A NUL ends a line. */
	CHECK(groups_collect("a:x:7:kei\0,bob\nb:x:8:bob", 24U, "bob", 1, groups, 16U, &count) == 0 &&
	    count == 2U && groups[1] == 8);

	/* The same from a file. */
	sudo_test_group_file = join(work, "/absent/group", "");
	CHECK(groups_read("kei", 1000, groups, 16U, &count) == ENOENT && count == 0U);
	file = join(work, "/group", "");
	write_file(file, good, strlen(good));
	sudo_test_group_file = file;
	CHECK(groups_read("kei", 1000, groups, 16U, &count) == 0 && count == 4U && groups[3] == 60);

	/* Lines past the first 1024 bytes are read, and a line longer than that whole. */
	many = malloc(8192U);
	if (many == NULL)
		exit(2);
	used = 0;
	for (index = 0; index < 100U; index++)
		used += (size_t)snprintf(many + used, 8192U - used, "f%zu:x:%zu:bob\n", index, 100U + index);
	CHECK(used > 1024U);
	(void)snprintf(many + used, 8192U - used, "late:x:88:kei\n%s", long_line);
	file = join(work, "/group-long", "");
	write_file(file, many, strlen(many));
	sudo_test_group_file = file;
	CHECK(groups_read("kei", 1000, groups, 16U, &count) == 0 && count == 3U && groups[1] == 88 && groups[2] == 77);

	/* A file of 65535 bytes is read; 64 KiB and more are not. */
	for (length = SUDO_GROUPS_FILE_MAX - 1U; length <= SUDO_GROUPS_FILE_MAX + 1U; length++) {
		padded = repeat('#', length);
		memcpy(padded, "a:x:5:kei\n", 10U);
		file = join(work, "/group-size", "");
		write_file(file, padded, length);
		sudo_test_group_file = file;
		if (length < SUDO_GROUPS_FILE_MAX) {
			CHECK(groups_read("kei", 1000, groups, 16U, &count) == 0 && count == 2U && groups[1] == 5);
		} else {
			CHECK(groups_read("kei", 1000, groups, 16U, &count) == EFBIG && count == 0U);
		}
		free(padded);
	}
}
